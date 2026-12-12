#include "compiler.h"
#include "builtin_purity.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <variant>

#include "core/errors.h"
#include "core/util.h"
#include "ffi_types.h"

namespace {

// Throws a compile error with the position of the current node.
[[noreturn]] void fail(const std::string& message, int line, int col) {
  throw CompileError{message, line, col};
}

// Maximum nesting depth of the compiler's recursive AST walk. It bounds the C++
// stack a single compilation can consume: the smallest default thread stack we
// target is Windows' 1 MiB, and MSVC's frames are larger than GCC's, so the
// limit is kept well below what a 1 MiB stack could hold at the GCC rate. It is
// larger than the parser's own limit because a left-associative chain
// (`1 + 1 + ...`) is parsed iteratively and reaches the compiler as a deep tree
// that the parser never counted. It stays far above any nesting a real program
// reaches.
constexpr int kMaxCompileDepth = 256;

// True for a `nil` literal, the right-hand side of the `x != nil` narrowing
// check (PHASE 6.7.4).
bool isNilLiteral(const Expr& expr) {
  const auto* literal = std::get_if<LiteralExpr>(&expr.node);
  return literal != nullptr && literal->value.isNil();
}

// True when a statement cannot fall through: `return`, `break`, `continue`, a
// block whose last statement cannot fall through, an `if` with both branches
// closed, or a `switch` with a `default` and every clause closed. Used by the
// flow narrowing: `if (isError(v)) { return ...; }` proves `v` is not an error
// on the code that follows. Anything the walk does not list falls through, so a
// construct it does not understand loses the narrowing instead of widening it.
bool stmtAlwaysExits(const Stmt& stmt) {
  return std::visit(
      [](const auto& node) -> bool {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ReturnStmt> || std::is_same_v<T, BreakStmt> ||
                      std::is_same_v<T, ContinueStmt>) {
          return true;
        } else if constexpr (std::is_same_v<T, BlockStmt>) {
          return !node.stmts.empty() && stmtAlwaysExits(*node.stmts.back());
        } else if constexpr (std::is_same_v<T, IfStmt>) {
          return node.elseBranch != nullptr && stmtAlwaysExits(*node.thenBranch) &&
                 stmtAlwaysExits(*node.elseBranch);
        } else if constexpr (std::is_same_v<T, SwitchStmt>) {
          if (node.defaultBody == nullptr || !stmtAlwaysExits(*node.defaultBody)) return false;
          for (const SwitchCase& clause : node.cases) {
            if (clause.body == nullptr || !stmtAlwaysExits(*clause.body)) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, MatchStmt>) {
          // The match is exhaustive, so one of the arms or the `default` always
          // runs; every one of them must leave the statement.
          if (node.defaultBody == nullptr || !stmtAlwaysExits(*node.defaultBody)) return false;
          for (const MatchArm& arm : node.arms) {
            if (arm.body == nullptr || !stmtAlwaysExits(*arm.body)) return false;
          }
          return true;
        }
        return false;
      },
      stmt.node);
}

// True when the static type is a `Future`, including a union that can hold one.
// A union is rejected because the runtime value may be the future branch.
bool isFutureType(const TypeRef& type) {
  if (!type.isPresent()) return false;
  if (type.name == "Future") return true;
  for (const std::string& alternative : type.alternatives) {
    if (alternative == "Future") return true;
  }
  return false;
}

// Compile-time substitution for generic declarations (post-1.0 generics). A type
// parameter is just a name in the current declaration's scope; the runtime
// value is still dynamic, so a generic function is compiled once and every call
// only checks its arguments against the substituted signature.
using TypeBindings = std::unordered_map<std::string, TypeRef>;

bool isTypeParameter(const std::string& name, const std::vector<std::string>& params) {
  return std::find(params.begin(), params.end(), name) != params.end();
}

bool sameInferredType(const TypeRef& a, const TypeRef& b) {
  if (!a.isPresent() || !b.isPresent()) return true;
  if (a.name != b.name || a.nullable != b.nullable || a.typeArgs.size() != b.typeArgs.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.typeArgs.size(); ++i) {
    if (!sameInferredType(a.typeArgs[i], b.typeArgs[i])) return false;
  }
  return true;
}

TypeRef substituteType(const TypeRef& type, const TypeBindings& bindings) {
  if (!type.isPresent()) return type;
  auto bound = bindings.find(type.name);
  if (bound != bindings.end()) {
    TypeRef result = bound->second;
    result.nullable = result.nullable || type.nullable;
    return result;
  }
  TypeRef result = type;
  for (TypeRef& arg : result.typeArgs) arg = substituteType(arg, bindings);
  for (std::string& alternative : result.alternatives) {
    auto replacement = bindings.find(alternative);
    if (replacement != bindings.end() && replacement->second.isPresent()) {
      alternative = replacement->second.name;
    }
  }
  for (std::string& callbackParam : result.callbackParams) {
    auto replacement = bindings.find(callbackParam);
    if (replacement != bindings.end() && replacement->second.isPresent()) {
      callbackParam = replacement->second.name;
    }
  }
  if (!result.callbackReturn.empty()) {
    auto replacement = bindings.find(result.callbackReturn);
    if (replacement != bindings.end() && replacement->second.isPresent()) {
      result.callbackReturn = replacement->second.name;
    }
  }
  return result;
}

// Infers the type arguments of a generic declaration from one parameter
// pattern and one actual argument. A parameter that is not a type parameter is
// not a constraint here: the ordinary assignability check runs after the
// substitution. Returns false when an already-bound parameter is contradicted.
bool unifyType(const TypeRef& pattern, const TypeRef& actual,
               const std::vector<std::string>& typeParams, TypeBindings& bindings) {
  if (!pattern.isPresent() || pattern.name == "any") return true;
  if (isTypeParameter(pattern.name, typeParams)) {
    if (!actual.isPresent() || actual.name == "nil") return true;
    auto found = bindings.find(pattern.name);
    if (found == bindings.end()) {
      bindings[pattern.name] = actual;
      return true;
    }
    return sameInferredType(found->second, actual);
  }
  if (!actual.isPresent() || pattern.name != actual.name ||
      pattern.typeArgs.size() != actual.typeArgs.size()) {
    return true;
  }
  for (std::size_t i = 0; i < pattern.typeArgs.size(); ++i) {
    if (!unifyType(pattern.typeArgs[i], actual.typeArgs[i], typeParams, bindings)) return false;
  }
  return true;
}

// Cancellation (PHASE 11.2.5b) and chaining (PHASE 11.2.6). These are the
// members a `Future` exposes; the factory stores a bound closure for each, so
// the method form needs no static type. Mentioning one is a use of the
// scheduler, so the prelude is emitted even without `await`/`spawn`/`yield`.
constexpr const char* kAsyncCancelName = "cancel";
constexpr const char* kAsyncThenName = "then";
constexpr const char* kAsyncCatchName = "catch";

bool isFutureMemberName(const std::string& name) {
  return name == kAsyncCancelName || name == kAsyncThenName || name == kAsyncCatchName;
}

bool stmtContainsAsync(const Stmt& stmt);

bool exprContainsAsync(const Expr& expr) {
  return std::visit(
      [&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, AwaitExpr> || std::is_same_v<T, SpawnExpr> ||
                      std::is_same_v<T, YieldExpr>) {
          return true;
        } else if constexpr (std::is_same_v<T, InterpExpr>) {
          for (const InterpPart& part : node.parts) {
            if (const auto* inner = std::get_if<ExprPtr>(&part.content)) {
              if (*inner && exprContainsAsync(**inner)) return true;
            }
          }
          return false;
        } else if constexpr (std::is_same_v<T, ArrayExpr>) {
          for (const ExprPtr& element : node.elements) {
            if (element && exprContainsAsync(*element)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, MapExpr>) {
          for (const MapEntry& entry : node.entries) {
            if (entry.keyExpr && exprContainsAsync(*entry.keyExpr)) return true;
            if (entry.value && exprContainsAsync(*entry.value)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, StructLitExpr>) {
          for (const StructLitEntry& entry : node.entries) {
            if (entry.value && exprContainsAsync(*entry.value)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, UnaryExpr> || std::is_same_v<T, NonNullExpr>) {
          return node.operand && exprContainsAsync(*node.operand);
        } else if constexpr (std::is_same_v<T, BinaryExpr>) {
          return (node.lhs && exprContainsAsync(*node.lhs)) ||
                 (node.rhs && exprContainsAsync(*node.rhs));
        } else if constexpr (std::is_same_v<T, AssignExpr>) {
          return (node.target && exprContainsAsync(*node.target)) ||
                 (node.value && exprContainsAsync(*node.value));
        } else if constexpr (std::is_same_v<T, TernaryExpr>) {
          return (node.condition && exprContainsAsync(*node.condition)) ||
                 (node.thenExpr && exprContainsAsync(*node.thenExpr)) ||
                 (node.elseExpr && exprContainsAsync(*node.elseExpr));
        } else if constexpr (std::is_same_v<T, CallExpr>) {
          if (node.callee && exprContainsAsync(*node.callee)) return true;
          if (node.callee) {
            if (const auto* callee = std::get_if<VariableExpr>(&node.callee->node)) {
              if (callee->name == kAsyncCancelName) return true;
            } else if (const auto* member = std::get_if<MemberExpr>(&node.callee->node)) {
              if (isFutureMemberName(member->name)) return true;
            }
          }
          for (const ExprPtr& arg : node.args) {
            if (arg && exprContainsAsync(*arg)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, IndexExpr>) {
          return (node.object && exprContainsAsync(*node.object)) ||
                 (node.index && exprContainsAsync(*node.index));
        } else if constexpr (std::is_same_v<T, SliceExpr>) {
          return (node.object && exprContainsAsync(*node.object)) ||
                 (node.start && exprContainsAsync(*node.start)) ||
                 (node.end && exprContainsAsync(*node.end)) ||
                 (node.step && exprContainsAsync(*node.step));
        } else if constexpr (std::is_same_v<T, MemberExpr>) {
          return node.object && exprContainsAsync(*node.object);
        } else if constexpr (std::is_same_v<T, RangeExpr>) {
          return (node.start && exprContainsAsync(*node.start)) ||
                 (node.end && exprContainsAsync(*node.end));
        } else if constexpr (std::is_same_v<T, TryExpr>) {
          return node.operand && exprContainsAsync(*node.operand);
        } else if constexpr (std::is_same_v<T, CatchExpr>) {
          return (node.operand && exprContainsAsync(*node.operand)) ||
                 (node.fallback && exprContainsAsync(*node.fallback));
        } else if constexpr (std::is_same_v<T, LambdaExpr>) {
          return node.isAsync || (node.body && stmtContainsAsync(*node.body));
        } else if constexpr (std::is_same_v<T, MatchExpr>) {
          if (node.subject && exprContainsAsync(*node.subject)) return true;
          for (const MatchArm& arm : node.arms) {
            if (arm.guard && exprContainsAsync(*arm.guard)) return true;
            if (arm.value && exprContainsAsync(*arm.value)) return true;
          }
          return node.defaultValue && exprContainsAsync(*node.defaultValue);
        } else if constexpr (std::is_same_v<T, LiteralExpr> || std::is_same_v<T, VariableExpr>) {
          return false;
        } else {
          static_assert(astDependentFalse<T>,
                        "exprContainsAsync: add the new expression node here");
        }
      },
      expr.node);
}

bool stmtContainsAsync(const Stmt& stmt) {
  return std::visit(
      [&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprStmt>) {
          return node.expr && exprContainsAsync(*node.expr);
        } else if constexpr (std::is_same_v<T, LetStmt>) {
          return node.init && exprContainsAsync(*node.init);
        } else if constexpr (std::is_same_v<T, FnDeclStmt>) {
          return node.isAsync || (node.body && stmtContainsAsync(*node.body));
        } else if constexpr (std::is_same_v<T, BlockStmt>) {
          for (const StmtPtr& inner : node.stmts) {
            if (inner && stmtContainsAsync(*inner)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, IfStmt>) {
          return (node.condition && exprContainsAsync(*node.condition)) ||
                 (node.thenBranch && stmtContainsAsync(*node.thenBranch)) ||
                 (node.elseBranch && stmtContainsAsync(*node.elseBranch));
        } else if constexpr (std::is_same_v<T, WhileStmt>) {
          return (node.condition && exprContainsAsync(*node.condition)) ||
                 (node.body && stmtContainsAsync(*node.body));
        } else if constexpr (std::is_same_v<T, DoWhileStmt>) {
          return (node.body && stmtContainsAsync(*node.body)) ||
                 (node.condition && exprContainsAsync(*node.condition));
        } else if constexpr (std::is_same_v<T, ForStmt>) {
          return (node.init && stmtContainsAsync(*node.init)) ||
                 (node.condition && exprContainsAsync(*node.condition)) ||
                 (node.step && exprContainsAsync(*node.step)) ||
                 (node.body && stmtContainsAsync(*node.body));
        } else if constexpr (std::is_same_v<T, ForInStmt>) {
          return (node.iterable && exprContainsAsync(*node.iterable)) ||
                 (node.body && stmtContainsAsync(*node.body));
        } else if constexpr (std::is_same_v<T, ReturnStmt>) {
          return node.value && exprContainsAsync(*node.value);
        } else if constexpr (std::is_same_v<T, SwitchStmt>) {
          if (node.subject && exprContainsAsync(*node.subject)) return true;
          for (const SwitchCase& entry : node.cases) {
            for (const ExprPtr& value : entry.values) {
              if (value && exprContainsAsync(*value)) return true;
            }
            if (entry.body && stmtContainsAsync(*entry.body)) return true;
          }
          return node.defaultBody && stmtContainsAsync(*node.defaultBody);
        } else if constexpr (std::is_same_v<T, MatchStmt>) {
          if (node.subject && exprContainsAsync(*node.subject)) return true;
          for (const MatchArm& arm : node.arms) {
            // A pattern value is a constant (the parser admits no call there),
            // so only the guard and the body can contain an `async` form.
            if (arm.guard && exprContainsAsync(*arm.guard)) return true;
            if (arm.body && stmtContainsAsync(*arm.body)) return true;
          }
          return node.defaultBody && stmtContainsAsync(*node.defaultBody);
        } else if constexpr (std::is_same_v<T, DeferStmt>) {
          return node.body && stmtContainsAsync(*node.body);
        } else if constexpr (std::is_same_v<T, ExternBlockStmt>) {
          for (const FnDeclStmt& decl : node.decls) {
            if (decl.body && stmtContainsAsync(*decl.body)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, StructDeclStmt> || std::is_same_v<T, EnumDeclStmt> ||
                             std::is_same_v<T, AnnotationDeclStmt> ||
                             std::is_same_v<T, BreakStmt> || std::is_same_v<T, ContinueStmt> ||
                             std::is_same_v<T, ImportStmt>) {
          return false;
        } else {
          static_assert(astDependentFalse<T>, "stmtContainsAsync: add the new statement node here");
        }
      },
      stmt.node);
}

// True when an expression of *this* function body contains an `await` or a
// `yield` (PHASE 11.2.3). A nested lambda or function is its own step, so the
// walk stops there; `spawn` is not a suspension, but an `await` in its operand
// belongs to this body.
bool exprContainsSuspension(const Expr& expr) {
  return std::visit(
      [&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, AwaitExpr> || std::is_same_v<T, YieldExpr>) {
          return true;
        } else if constexpr (std::is_same_v<T, SpawnExpr>) {
          return node.operand && exprContainsSuspension(*node.operand);
        } else if constexpr (std::is_same_v<T, InterpExpr>) {
          for (const InterpPart& part : node.parts) {
            if (const auto* inner = std::get_if<ExprPtr>(&part.content)) {
              if (*inner && exprContainsSuspension(**inner)) return true;
            }
          }
          return false;
        } else if constexpr (std::is_same_v<T, ArrayExpr>) {
          for (const ExprPtr& element : node.elements) {
            if (element && exprContainsSuspension(*element)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, MapExpr>) {
          for (const MapEntry& entry : node.entries) {
            if (entry.keyExpr && exprContainsSuspension(*entry.keyExpr)) return true;
            if (entry.value && exprContainsSuspension(*entry.value)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, StructLitExpr>) {
          for (const StructLitEntry& entry : node.entries) {
            if (entry.value && exprContainsSuspension(*entry.value)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, UnaryExpr> || std::is_same_v<T, NonNullExpr>) {
          return node.operand && exprContainsSuspension(*node.operand);
        } else if constexpr (std::is_same_v<T, BinaryExpr>) {
          return (node.lhs && exprContainsSuspension(*node.lhs)) ||
                 (node.rhs && exprContainsSuspension(*node.rhs));
        } else if constexpr (std::is_same_v<T, AssignExpr>) {
          return (node.target && exprContainsSuspension(*node.target)) ||
                 (node.value && exprContainsSuspension(*node.value));
        } else if constexpr (std::is_same_v<T, TernaryExpr>) {
          return (node.condition && exprContainsSuspension(*node.condition)) ||
                 (node.thenExpr && exprContainsSuspension(*node.thenExpr)) ||
                 (node.elseExpr && exprContainsSuspension(*node.elseExpr));
        } else if constexpr (std::is_same_v<T, CallExpr>) {
          if (node.callee && exprContainsSuspension(*node.callee)) return true;
          for (const ExprPtr& arg : node.args) {
            if (arg && exprContainsSuspension(*arg)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, IndexExpr>) {
          return (node.object && exprContainsSuspension(*node.object)) ||
                 (node.index && exprContainsSuspension(*node.index));
        } else if constexpr (std::is_same_v<T, SliceExpr>) {
          return (node.object && exprContainsSuspension(*node.object)) ||
                 (node.start && exprContainsSuspension(*node.start)) ||
                 (node.end && exprContainsSuspension(*node.end)) ||
                 (node.step && exprContainsSuspension(*node.step));
        } else if constexpr (std::is_same_v<T, MemberExpr>) {
          return node.object && exprContainsSuspension(*node.object);
        } else if constexpr (std::is_same_v<T, RangeExpr>) {
          return (node.start && exprContainsSuspension(*node.start)) ||
                 (node.end && exprContainsSuspension(*node.end));
        } else if constexpr (std::is_same_v<T, TryExpr>) {
          return node.operand && exprContainsSuspension(*node.operand);
        } else if constexpr (std::is_same_v<T, CatchExpr>) {
          return (node.operand && exprContainsSuspension(*node.operand)) ||
                 (node.fallback && exprContainsSuspension(*node.fallback));
        } else if constexpr (std::is_same_v<T, MatchExpr>) {
          if (node.subject && exprContainsSuspension(*node.subject)) return true;
          for (const MatchArm& arm : node.arms) {
            if (arm.guard && exprContainsSuspension(*arm.guard)) return true;
            if (arm.value && exprContainsSuspension(*arm.value)) return true;
          }
          return node.defaultValue && exprContainsSuspension(*node.defaultValue);
        } else if constexpr (std::is_same_v<T, LiteralExpr> || std::is_same_v<T, VariableExpr> ||
                             std::is_same_v<T, LambdaExpr>) {
          // A lambda body is its own step, so its `await` is not this one's.
          return false;
        } else {
          static_assert(astDependentFalse<T>,
                        "exprContainsSuspension: add the new expression node here");
        }
      },
      expr.node);
}

bool stmtContainsSuspension(const Stmt& stmt) {
  return std::visit(
      [&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprStmt>) {
          return node.expr && exprContainsSuspension(*node.expr);
        } else if constexpr (std::is_same_v<T, LetStmt>) {
          return node.init && exprContainsSuspension(*node.init);
        } else if constexpr (std::is_same_v<T, BlockStmt>) {
          for (const StmtPtr& inner : node.stmts) {
            if (inner && stmtContainsSuspension(*inner)) return true;
          }
          return false;
        } else if constexpr (std::is_same_v<T, IfStmt>) {
          return (node.condition && exprContainsSuspension(*node.condition)) ||
                 (node.thenBranch && stmtContainsSuspension(*node.thenBranch)) ||
                 (node.elseBranch && stmtContainsSuspension(*node.elseBranch));
        } else if constexpr (std::is_same_v<T, WhileStmt>) {
          return (node.condition && exprContainsSuspension(*node.condition)) ||
                 (node.body && stmtContainsSuspension(*node.body));
        } else if constexpr (std::is_same_v<T, DoWhileStmt>) {
          return (node.body && stmtContainsSuspension(*node.body)) ||
                 (node.condition && exprContainsSuspension(*node.condition));
        } else if constexpr (std::is_same_v<T, ForStmt>) {
          return (node.init && stmtContainsSuspension(*node.init)) ||
                 (node.condition && exprContainsSuspension(*node.condition)) ||
                 (node.step && exprContainsSuspension(*node.step)) ||
                 (node.body && stmtContainsSuspension(*node.body));
        } else if constexpr (std::is_same_v<T, ForInStmt>) {
          return (node.iterable && exprContainsSuspension(*node.iterable)) ||
                 (node.body && stmtContainsSuspension(*node.body));
        } else if constexpr (std::is_same_v<T, ReturnStmt>) {
          return node.value && exprContainsSuspension(*node.value);
        } else if constexpr (std::is_same_v<T, SwitchStmt>) {
          if (node.subject && exprContainsSuspension(*node.subject)) return true;
          for (const SwitchCase& entry : node.cases) {
            for (const ExprPtr& value : entry.values) {
              if (value && exprContainsSuspension(*value)) return true;
            }
            if (entry.body && stmtContainsSuspension(*entry.body)) return true;
          }
          return node.defaultBody && stmtContainsSuspension(*node.defaultBody);
        } else if constexpr (std::is_same_v<T, MatchStmt>) {
          if (node.subject && exprContainsSuspension(*node.subject)) return true;
          for (const MatchArm& arm : node.arms) {
            if (arm.guard && exprContainsSuspension(*arm.guard)) return true;
            if (arm.body && stmtContainsSuspension(*arm.body)) return true;
          }
          return node.defaultBody && stmtContainsSuspension(*node.defaultBody);
        } else if constexpr (std::is_same_v<T, DeferStmt>) {
          return node.body && stmtContainsSuspension(*node.body);
        } else if constexpr (std::is_same_v<T, FnDeclStmt>) {
          // A nested function is its own step; its body does not suspend this one.
          return false;
        } else if constexpr (std::is_same_v<T, StructDeclStmt> || std::is_same_v<T, EnumDeclStmt> ||
                             std::is_same_v<T, AnnotationDeclStmt> ||
                             std::is_same_v<T, BreakStmt> || std::is_same_v<T, ContinueStmt> ||
                             std::is_same_v<T, ImportStmt> || std::is_same_v<T, ExternBlockStmt>) {
          return false;
        } else {
          static_assert(astDependentFalse<T>,
                        "stmtContainsSuspension: add the new statement node here");
        }
      },
      stmt.node);
}

// The scheduler helpers (PHASE 11.2.2). They are ordinary Oskel over maps and
// arrays: the VM, AOT and WASM already run those, so no backend grows a second
// calling convention. The names use a `__oskel_` prefix so user code is very
// unlikely to collide; the compiler refers to them by the same constants.
constexpr const char* kAsyncSpawn = "__oskel_async_spawn";
constexpr const char* kAsyncAwait = "__oskel_async_await";
constexpr const char* kAsyncFinish = "__oskel_async_finish";
constexpr const char* kAsyncAwaited = "__oskel_async_awaited";
constexpr const char* kAsyncYield = "__oskel_async_yield";

// Registers the splitter reserves at the bottom of a suspending step frame
// (PHASE 11.2.3). The body's temporaries start above them, so the dispatch can
// use the window without saving or restoring it.
constexpr int kAsyncScratchCount = 8;

const char* kAsyncPreludeSource = R"OSKEL(
var __oskel_async_ready = [];
var __oskel_async_tasks = [];
var __oskel_async_rejected = [];
var __oskel_async_next_id = 0;
var __oskel_async_current = nil;
var __oskel_async_steps = 0;
// `__oskel_async_current` is the task whose step is running -- `sleep` and
// `awaitReady` publish their hint on it -- and `__oskel_async_steps` counts the
// steps, so a test can prove the drain loop parked instead of spinning.

fn __oskel_async_get(future, key) {
  return future.get("$" + key);
}

fn __oskel_async_set(future, key, value) {
  future.set("$" + key, value);
}

fn __oskel_async_track_rejection(future) {
  if (__oskel_async_get(future, "handled") != true) {
    __oskel_async_set(future, "handled", false);
    __oskel_async_rejected.push(future);
  }
}

fn __oskel_async_untrack_task(task) {
  if (task == nil) {
    return;
  }
  var i = 0;
  while (i < __oskel_async_tasks.length) {
    if (__oskel_async_tasks[i]["id"] == task["id"]) {
      __oskel_async_tasks.removeAt(i);
    } else {
      i = i + 1;
    }
  }
}

fn __oskel_async_settle(future, value) {
  __oskel_async_set(future, "state", "fulfilled");
  __oskel_async_set(future, "value", value);
  __oskel_async_set(future, "error", nil);
  __oskel_async_untrack_task(__oskel_async_get(future, "task"));
  let waiters = __oskel_async_get(future, "waiters");
  if (waiters != nil) {
    for waiter in waiters {
      waiter["waiting"] = false;
      waiter["enqueued"] = true;
      __oskel_async_ready.push(waiter);
    }
    waiters.clear();
  }
  // An async body that returns an error value is a rejection the caller must
  // observe; a fire-and-forget task that settles with one is reported at the
  // end of the script. Awaited futures were marked handled before the read.
  if (isError(value)) {
    __oskel_async_track_rejection(future);
  }
}

fn __oskel_async_reject(future, err) {
  __oskel_async_set(future, "state", "rejected");
  __oskel_async_set(future, "value", nil);
  __oskel_async_set(future, "error", err);
  __oskel_async_untrack_task(__oskel_async_get(future, "task"));
  let waiters = __oskel_async_get(future, "waiters");
  if (waiters != nil) {
    for waiter in waiters {
      waiter["waiting"] = false;
      waiter["enqueued"] = true;
      __oskel_async_ready.push(waiter);
    }
    waiters.clear();
  }
  __oskel_async_track_rejection(future);
}

fn __oskel_async_step(task) {
  let future = task["future"];
  if (__oskel_async_get(future, "state") != "pending") {
    return;
  }
  task["running"] = true;
  // The hints describe one step: a task that stopped sleeping must not leave a
  // past deadline behind, or the drain loop would park for 1 ms forever.
  task["deadline"] = nil;
  task["waitFds"] = nil;
  __oskel_async_steps = __oskel_async_steps + 1;
  let previous = __oskel_async_current;
  __oskel_async_current = task;
  let step = task["step"];
  let status = step(task);
  __oskel_async_current = previous;
  task["running"] = false;
  // A task may cancel itself (or be cancelled) while its step runs; the
  // settlement already happened, so the status it returned is discarded.
  if (__oskel_async_get(future, "state") != "pending") {
    return;
  }
  let kind = status["kind"];
  if (kind == "done") {
    __oskel_async_settle(future, status["value"]);
  } else if (kind == "failed") {
    __oskel_async_reject(future, status["error"]);
  } else if (kind == "yielded") {
    task["waiting"] = false;
    task["enqueued"] = true;
    __oskel_async_ready.push(task);
  } else {
    // Suspended on another future: wait until it settles, then the waiter is
    // enqueued again. The single-threaded scheduler makes the check race-free.
    let waiting = status["future"];
    if (waiting == nil) {
      __oskel_async_reject(future, error("async task suspended without a Future"));
    } else if (__oskel_async_get(waiting, "state") != "pending") {
      task["waiting"] = false;
      task["enqueued"] = true;
      __oskel_async_ready.push(task);
    } else {
      task["waiting"] = true;
      __oskel_async_get(waiting, "waiters").push(task);
    }
  }
}

fn __oskel_async_spawn(future) {
  if (future == nil) {
    panic(error("spawn expects a Future"));
  }
  if (__oskel_async_get(future, "state") != "pending") {
    return future;
  }
  let task = __oskel_async_get(future, "task");
  if (task == nil) {
    panic(error("spawn expects a Future created by an async function"));
  }
  if (task["running"] == true) {
    return future;
  }
  if (task["waiting"] == true) {
    return future;
  }
  if (task["enqueued"] == false) {
    task["enqueued"] = true;
    __oskel_async_ready.push(task);
  }
  return future;
}

// Runs every ready task, and parks on the host when none may run yet but some
// task is waiting on a deadline or a descriptor.
fn __oskel_async_drain() {
  while (true) {
    let index = __oskel_async_due_index();
    if (index >= 0) {
      let task = __oskel_async_ready.removeAt(index);
      task["enqueued"] = false;
      __oskel_async_step(task);
      continue;
    }
    if (__oskel_async_park_ms < 0 && __oskel_async_park_fds.length == 0) {
      // Nothing can wake the loop: every remaining task waits on a future that
      // cannot settle. `await` and `finish` report it as a deadlock.
      return;
    }
    let woke = $wait(__oskel_async_park_fds, __oskel_async_park_ms);
    // A descriptor wake-up does not say which task owns it. Requeue every
    // task waiting on a descriptor so each can re-check its own `$wait([f], 0)`;
    // the ones whose descriptor is still idle publish it again and yield. A
    // timer wake-up leaves them parked, because their deadline may be later.
    if (woke && __oskel_async_park_fds.length > 0) {
      for task in __oskel_async_ready {
        if (task["waitFds"] != nil) {
          task["waitFds"] = nil;
          task["deadline"] = nil;
        }
      }
    }
  }
}

// Registers (or clears, with nil) the running task's deadline. A cancelled
// task keeps the hint until its next step, which clears it.
fn __oskel_async_set_deadline(deadline) {
  if (__oskel_async_current != nil) {
    __oskel_async_current["deadline"] = deadline;
  }
}

fn __oskel_async_set_wait_fds(fds) {
  if (__oskel_async_current != nil) {
    __oskel_async_current["waitFds"] = fds;
  }
}

fn __oskel_async_awaited(future) {
  if (future != nil) {
    __oskel_async_set(future, "handled", true);
  }
}

fn __oskel_async_finish() {
  __oskel_async_drain();
  for task in __oskel_async_tasks {
    if (task["waiting"] == true) {
      let future = task["future"];
      if (__oskel_async_get(future, "state") == "pending") {
        panic(error("async deadlock: task '" + str(task["name"]) +
                   "' is waiting on a pending Future that cannot run"));
      }
    }
  }
  for future in __oskel_async_rejected {
    if (__oskel_async_get(future, "handled") != true) {
      var err = __oskel_async_get(future, "error");
      if (err == nil) {
        err = __oskel_async_get(future, "value");
      }
      panic(error("async: unhandled rejection: " + str(err)));
    }
  }
}

fn __oskel_async_await(future) {
  if (future == nil) {
    panic(error("await expects a Future"));
  }
  __oskel_async_set(future, "handled", true);
  if (__oskel_async_get(future, "state") == "pending") {
    __oskel_async_spawn(future);
    __oskel_async_drain();
  }
  if (__oskel_async_get(future, "state") == "pending") {
    panic(error("async deadlock: await on a pending Future that cannot run"));
  }
  return future;
}

// The scheduler's park window: `__oskel_async_park_ms` is the earliest deadline
// (-1 when no task declared one) and `__oskel_async_park_fds` the union of the
// descriptors the waiting tasks are waiting on.
var __oskel_async_park_ms = -1;
var __oskel_async_park_fds = [];

// Adds a task's deadline and descriptors to the park window and reports
// whether it is waiting on something at all.
fn __oskel_async_collect_park(task) {
  var parked = false;
  let deadline = task["deadline"];
  if (deadline != nil) {
    let left = deadline - clock();
    if (left > 0) {
      parked = true;
      let waitMs = int(left * 1000.0) + 1;
      if (__oskel_async_park_ms < 0 || waitMs < __oskel_async_park_ms) {
        __oskel_async_park_ms = waitMs;
      }
    }
  }
  let fds = task["waitFds"];
  if (fds != nil) {
    parked = true;
    for fd in fds {
      __oskel_async_park_fds.push(fd);
    }
  }
  return parked;
}

// The index of the ready task to run now, or -1 when every ready task is
// parked. The deadline decides, not the queue position: a task whose deadline
// has not passed is still sleeping, and running it because a *later* task came
// due burns a step on work that cannot make progress. A task with neither a
// deadline nor a descriptor is a fairness yield and runs once no deadline has
// passed.
fn __oskel_async_due_index() {
  __oskel_async_park_fds.clear();
  __oskel_async_park_ms = -1;
  // The task that called in here through `yield` is not in the queue, so its
  // own deadline has to reach the park window: without it a `sleep` inside the
  // running task spins on `clock()` instead of parking.
  if (__oskel_async_current != nil) {
    __oskel_async_collect_park(__oskel_async_current);
  }
  var runnable = -1;
  var due = -1;
  var dueDeadline = 0.0;
  let now = clock();
  var i = 0;
  while (i < __oskel_async_ready.length) {
    let task = __oskel_async_ready[i];
    let deadline = task["deadline"];
    if (deadline != nil && deadline <= now && (due < 0 || deadline < dueDeadline)) {
      due = i;
      dueDeadline = deadline;
    }
    if (!__oskel_async_collect_park(task) && runnable < 0) {
      runnable = i;
    }
    i = i + 1;
  }
  if (due >= 0) {
    return due;
  }
  return runnable;
}

fn __oskel_async_yield() {
  __oskel_async_drain();
  return nil;
}

// Cancellation (PHASE 11.2.5b). The scheduler is cooperative and single
// threaded, so a task can only be retired while it is not running: never
// started, or suspended on a future. Cancelling settles the future with an
// error value and marks it handled first, so an `await` observes the value and
// the end-of-script scan does not report the cancellation as a rejection
// nobody handled -- cancelling is deliberate.
fn __oskel_async_untrack_ready(task) {
  var i = 0;
  while (i < __oskel_async_ready.length) {
    if (__oskel_async_ready[i]["id"] == task["id"]) {
      __oskel_async_ready.removeAt(i);
    } else {
      i = i + 1;
    }
  }
}

fn __oskel_async_untrack_waiter(task) {
  let awaiting = task["awaiting"];
  if (awaiting == nil) {
    return;
  }
  let waiters = __oskel_async_get(awaiting, "waiters");
  if (waiters == nil) {
    return;
  }
  var i = 0;
  while (i < waiters.length) {
    if (waiters[i]["id"] == task["id"]) {
      waiters.removeAt(i);
    } else {
      i = i + 1;
    }
  }
}

fn __oskel_async_cancel(future): bool {
  if (type(future) != "Future") {
    panic(error("cancel expects a Future"));
  }
  if (__oskel_async_get(future, "state") != "pending") {
    return false;
  }
  let task = __oskel_async_get(future, "task");
  if (task != nil) {
    __oskel_async_untrack_ready(task);
    if (task["waiting"] == true) {
      __oskel_async_untrack_waiter(task);
      task["waiting"] = false;
    }
    task["enqueued"] = false;
  }
  __oskel_async_set(future, "handled", true);
  __oskel_async_settle(future, error("async task cancelled"));
  return true;
}

// The public spelling: user code may still declare its own `cancel`, which
// shadows this binding; the scheduler never calls it by this name.
fn cancel(future): bool {
  return __oskel_async_cancel(future);
}

// `future.cancel()`: the factory stores this closure in the future map, so the
// method form reaches the same helper and works whatever the static type of
// the receiver is.
fn __oskel_async_future_cancel(future) {
  return () => __oskel_async_cancel(future);
}

// Chaining (PHASE 11.2.6). A callback may be synchronous or an async function;
// a returned Future is flattened, so `f.then(g).then(h)` keeps one future per
// link. `then` propagates an error value without calling the callback; `catch`
// is the recovery path.
async fn __oskel_async_then(future, cb) {
  let value = await future;
  if (isError(value)) {
    return value;
  }
  let result = cb(value);
  if (type(result) == "Future") {
    return await result;
  }
  return result;
}

fn __oskel_async_future_then(future) {
  return (cb) => __oskel_async_then(future, cb);
}

async fn __oskel_async_catch(future, cb) {
  let value = await future;
  if (!isError(value)) {
    return value;
  }
  let result = cb(value);
  if (type(result) == "Future") {
    return await result;
  }
  return result;
}

fn __oskel_async_future_catch(future) {
  return (cb) => __oskel_async_catch(future, cb);
}

// Joining and racing (PHASE 11.2.6). `joinAll` awaits every future in order
// and keeps each result (an error value stays in its slot); `allFutures` is the
// alias. The short names `join` and `all` are deliberately not used: an
// unqualified `std.path.join` or `std.collections.all` import already owns
// them. `race` marks every input handled and returns the first settled value,
// so a rejected loser cannot turn a deliberate race into an unhandled
// rejection.
async fn joinAll(futures: array): array {
  let values = [];
  for future in futures {
    values.push(await future);
  }
  return values;
}

async fn allFutures(futures: array): array {
  return await joinAll(futures);
}

async fn race(futures: array): any {
  if (futures.length == 0) {
    return nil;
  }
  for future in futures {
    __oskel_async_set(future, "handled", true);
    __oskel_async_spawn(future);
  }
  while (true) {
    for future in futures {
      if (__oskel_async_get(future, "state") != "pending") {
        return await future;
      }
    }
    yield();
  }
}

// A cooperative timer (PHASE 11.2.5b) over the event loop (PHASE 11.2.6c).
// The task publishes its deadline and yields; the drain loop parks the process
// on `$wait` until the earliest deadline instead of spinning on `clock()`, so
// a sleeping task costs no CPU while the other tasks keep running.
async fn sleep(ms: int): void {
  let until = clock() + ms / 1000.0;
  while (clock() < until) {
    __oskel_async_set_deadline(until);
    yield();
  }
  __oskel_async_set_deadline(nil);
}

// The I/O half of the event loop: parks until the descriptor behind `f` is
// readable, and reports false when `timeoutMs` elapses first (-1 waits without
// a bound). The task publishes the descriptor, so the drain loop waits on the
// union of every waiting task's descriptors and several readers share one
// `poll`; the timeout is published as a deadline for the same reason.
async fn awaitReady(f, timeoutMs: int): bool {
  var until = -1.0;
  if (timeoutMs >= 0) {
    until = clock() + timeoutMs / 1000.0;
  }
  var ready = $wait([f], 0);
  while (!ready) {
    if (until >= 0) {
      if (clock() >= until) {
        break;
      }
      __oskel_async_set_deadline(until);
    }
    __oskel_async_set_wait_fds([f]);
    yield();
    ready = $wait([f], 0);
  }
  __oskel_async_set_wait_fds(nil);
  __oskel_async_set_deadline(nil);
  return ready;
}
)OSKEL";

}  // namespace

Compiler::DepthGuard::DepthGuard(const Compiler& compiler) : compiler_(compiler) {
  if (++compiler_.depth_ > kMaxCompileDepth) {
    --compiler_.depth_;
    fail("expression nesting is too deep", compiler_.currentLine_, compiler_.currentCol_);
  }
}

Compiler::DepthGuard::~DepthGuard() { --compiler_.depth_; }

namespace {

// Splits a dotted module path into its segments: "std.math" -> {"std","math"}.
std::vector<std::string> splitDotted(const std::string& path) {
  std::vector<std::string> segments;
  size_t start = 0;
  while (start <= path.size()) {
    size_t dot = path.find('.', start);
    if (dot == std::string::npos) {
      segments.push_back(path.substr(start));
      break;
    }
    segments.push_back(path.substr(start, dot - start));
    start = dot + 1;
  }
  return segments;
}

// The names a block declares at its own top level (`let`/`var`/`fn`). Such a
// declaration wins over an import binding, so the import pre-scans must not
// claim it as a module-local global.
std::unordered_set<std::string> topLevelDeclaredNames(const BlockStmt& block) {
  std::unordered_set<std::string> names;
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* let = std::get_if<LetStmt>(&child->node)) {
      names.insert(let->name);
    } else if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      names.insert(fn->name);
    }
  }
  return names;
}

// Flattens a member chain `a.b.c` into its root name (`a`) and the member names
// that follow it ({"b","c"}). Returns false when the base of the chain is not a
// plain variable — `f().x` or `a[0].x` cannot name an imported module, so the
// caller has nothing to resolve. Used to recognise a qualified access to a
// module export (`std.math.pow`).
bool flattenMemberPath(const MemberExpr& member, std::string& root,
                       std::vector<std::string>& members) {
  const Expr* object = member.object.get();
  if (object == nullptr) return false;
  if (const auto* inner = std::get_if<MemberExpr>(&object->node)) {
    if (!flattenMemberPath(*inner, root, members)) return false;
    members.push_back(member.name);
    return true;
  }
  const auto* variable = std::get_if<VariableExpr>(&object->node);
  if (variable == nullptr) return false;
  root = variable->name;
  members.push_back(member.name);
  return true;
}

// Human-readable operator name, used only for diagnostics.
std::string opName(Tok op) {
  switch (op) {
    case Tok::Plus:
      return "+";
    case Tok::Minus:
      return "-";
    case Tok::Star:
      return "*";
    case Tok::Slash:
      return "/";
    case Tok::Percent:
      return "%";
    case Tok::StarStar:
      return "**";
    case Tok::EqEq:
      return "==";
    case Tok::BangEq:
      return "!=";
    case Tok::Lt:
      return "<";
    case Tok::LtEq:
      return "<=";
    case Tok::Gt:
      return ">";
    case Tok::GtEq:
      return ">=";
    case Tok::AmpAmp:
      return "&&";
    case Tok::PipePipe:
      return "||";
    case Tok::QuestionQuestion:
      return "??";
    case Tok::Amp:
      return "&";
    case Tok::Pipe:
      return "|";
    case Tok::Caret:
      return "^";
    case Tok::Shl:
      return "<<";
    case Tok::Shr:
      return ">>";
    case Tok::In:
      return "in";
    default:
      return "?";
  }
}

// Binary operators that already have a dedicated opcode.
bool binaryOpCode(Tok op, OpCode& out) {
  switch (op) {
    case Tok::Plus:
      out = OpCode::ADD;
      return true;
    case Tok::Minus:
      out = OpCode::SUB;
      return true;
    case Tok::Star:
      out = OpCode::MUL;
      return true;
    case Tok::Slash:
      out = OpCode::DIV;
      return true;
    case Tok::Percent:
      out = OpCode::MOD;
      return true;
    case Tok::StarStar:
      out = OpCode::POW;
      return true;
    case Tok::Amp:
      out = OpCode::BAND;
      return true;
    case Tok::Pipe:
      out = OpCode::BOR;
      return true;
    case Tok::Caret:
      out = OpCode::BXOR;
      return true;
    case Tok::Shl:
      out = OpCode::SHL;
      return true;
    case Tok::Shr:
      out = OpCode::SHR;
      return true;
    case Tok::EqEq:
      out = OpCode::EQ;
      return true;
    case Tok::BangEq:
      out = OpCode::NEQ;
      return true;
    case Tok::Lt:
      out = OpCode::LT;
      return true;
    case Tok::LtEq:
      out = OpCode::LTE;
      return true;
    case Tok::Gt:
      out = OpCode::GT;
      return true;
    case Tok::GtEq:
      out = OpCode::GTE;
      return true;
    default:
      return false;
  }
}

// Unary operators with their own semantics. `+x` is compiled as `x` instead.
bool unaryOpCode(Tok op, UnaryOp& out) {
  switch (op) {
    case Tok::Minus:
      out = UnaryOp::Negate;
      return true;
    case Tok::Bang:
      out = UnaryOp::Not;
      return true;
    case Tok::Tilde:
      out = UnaryOp::BitNot;
      return true;
    default:
      return false;
  }
}

// Compound assignment operators: `x op= y`.
bool compoundOpCode(Tok op, OpCode& out) {
  switch (op) {
    case Tok::PlusEq:
      out = OpCode::ADD;
      return true;
    case Tok::MinusEq:
      out = OpCode::SUB;
      return true;
    case Tok::StarEq:
      out = OpCode::MUL;
      return true;
    case Tok::SlashEq:
      out = OpCode::DIV;
      return true;
    case Tok::PercentEq:
      out = OpCode::MOD;
      return true;
    case Tok::StarStarEq:
      out = OpCode::POW;
      return true;
    case Tok::AmpEq:
      out = OpCode::BAND;
      return true;
    case Tok::PipeEq:
      out = OpCode::BOR;
      return true;
    case Tok::CaretEq:
      out = OpCode::BXOR;
      return true;
    case Tok::ShlEq:
      out = OpCode::SHL;
      return true;
    case Tok::ShrEq:
      out = OpCode::SHR;
      return true;
    default:
      return false;
  }
}

// The short-circuiting compound assignments `&&=`, `||=` and `??=`. Unlike
// `+=` and friends they cannot reuse the plain binary opcode: the target must
// be read once, written back only on the non-short-circuiting branch, and the
// result expression must still yield the target's final value.
bool isLogicalAssignOp(Tok op) {
  return op == Tok::AmpAmpEq || op == Tok::PipePipeEq || op == Tok::QuestionQuestionEq;
}

// `++`/`--` are represented as assignments with an implicit operand of one.
bool isUpdateOp(Tok op) { return op == Tok::PlusPlus || op == Tok::MinusMinus; }

// The union of two known types (PHASE 6.7.4), used to type `e catch d`: the
// result is either the operand or the fallback. `any` or an unknown on either
// side collapses to unknown, which keeps untyped code unchecked. `nil` folds
// into the nullable flag instead of becoming a member.
TypeRef unionOf(const TypeRef& a, const TypeRef& b) {
  if (!a.isPresent() || !b.isPresent() || a.name == "any" || b.name == "any") {
    return TypeRef{};
  }
  if (a.isCallback() || b.isCallback()) return TypeRef{};

  TypeRef result;
  result.name = a.name == "nil" ? b.name : a.name;
  result.nullable = a.nullable || b.nullable || a.name == "nil" || b.name == "nil";
  result.alternatives = a.name == "nil" ? b.alternatives : a.alternatives;
  auto push = [&result](const std::string& name) {
    if (name.empty() || name == "nil" || name == result.name) return;
    if (std::find(result.alternatives.begin(), result.alternatives.end(), name) ==
        result.alternatives.end()) {
      result.alternatives.push_back(name);
    }
  };
  for (const std::string& member : a.members()) push(member);
  for (const std::string& member : b.members()) push(member);
  return result;
}

}  // namespace

// ------------------------------------------------------------ registers and pools

int Compiler::allocReg() {
  int reg = nextReg_++;
  if (nextReg_ > maxReg_) maxReg_ = nextReg_;
  return reg;
}

void Compiler::freeReg(int count) {
  nextReg_ -= count;
  if (nextReg_ < 0) nextReg_ = 0;
}

int Compiler::addConstant(const Value& value) {
  for (size_t i = 0; i < bc_.constants.size(); ++i) {
    const Value& existing = bc_.constants[i];
    // The type is part of the identity: `1` (int) and `1.0` (float) are not
    // the same constant even though they are numerically equal.
    if (existing.type() == value.type() && existing.equals(value)) {
      return static_cast<int>(i);
    }
  }
  bc_.constants.push_back(value);
  return static_cast<int>(bc_.constants.size() - 1);
}

int Compiler::addString(const std::string& value) { return addConstant(Value(value)); }

int Compiler::emit(OpCode op, int a, int b, int c) {
  // Any ordinary emission invalidates a previous conditional `RETURN`: it is
  // only "the last instruction" until something else is emitted.
  lastWasConditionalReturn_ = false;
  Instruction instruction;
  instruction.op = op;
  instruction.a = a;
  instruction.b = b;
  instruction.c = c;
  instruction.line = currentLine_;
  instruction.col = currentCol_;
  return bytecodeEmit(bc_, instruction);
}

int Compiler::emitDeclareGlobal(int reg, const std::string& name, bool isImmutable) {
  const auto mode = isImmutable ? GlobalWrite::DeclareImmutable : GlobalWrite::DeclareMutable;
  return emit(OpCode::SETGLOBAL, reg, addString(name), static_cast<int>(mode));
}

int Compiler::emitAssignGlobal(int reg, const std::string& name) {
  return emit(OpCode::SETGLOBAL, reg, addString(name), static_cast<int>(GlobalWrite::Assign));
}

int Compiler::emitJump(OpCode op, int a) {
  Instruction instruction;
  instruction.op = op;
  instruction.a = a;
  instruction.jump = -1;  // pending backpatching
  instruction.line = currentLine_;
  instruction.col = currentCol_;
  return bytecodeEmit(bc_, instruction);
}

void Compiler::patchJump(int index, int target) {
  if (index < 0 || static_cast<size_t>(index) >= bc_.code.size()) {
    fail("internal compiler error: invalid jump", 0, 0);
  }
  bc_.code[static_cast<size_t>(index)].jump = target;
}

int Compiler::currentOffset() const { return static_cast<int>(bc_.code.size()); }

// ------------------------------------------------------------------ scopes

void Compiler::pushScope() {
  Scope scope;
  scope.baseSlot = nextLocal_;
  scopes_.push_back(std::move(scope));
}

void Compiler::popScope() {
  if (scopes_.size() <= 1) return;
  const int baseSlot = scopes_.back().baseSlot;
  // A slot a scope hands back is reused by a later sibling scope. The narrowing
  // is keyed by slot, so the entries of the scope that is leaving must go or
  // the next binding at the same slot inherits the old alternative.
  for (auto it = narrowing_.locals.begin(); it != narrowing_.locals.end();) {
    if (it->first >= baseSlot) {
      it = narrowing_.locals.erase(it);
    } else {
      ++it;
    }
  }
  nextLocal_ = baseSlot;
  scopes_.pop_back();
}

int Compiler::allocLocalSlot() {
  int slot = nextLocal_++;
  if (nextLocal_ > maxLocal_) maxLocal_ = nextLocal_;
  return slot;
}

int Compiler::declareLocal(const std::string& name, bool isImmutable, const TypeRef& type) {
  int slot = allocLocalSlot();
  // A fresh binding owns the slot: any narrowing the slot carried from an
  // earlier binding no longer describes it.
  narrowing_.locals.erase(slot);
  Scope& scope = scopes_.back();
  LocalVar var{name, slot, isImmutable, type};
  var.boxed = boxLocals_ && name != "$frame";
  scope.vars[name] = var;
  return slot;
}

bool Compiler::resolveLocalIn(const std::vector<Scope>& scopes, const std::string& name,
                              LocalVar& out) {
  // From the innermost scope to the outermost: the first match wins (shadowing).
  for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
    auto found = it->vars.find(name);
    if (found != it->vars.end()) {
      out = found->second;
      return true;
    }
  }
  return false;
}

bool Compiler::resolveLocal(const std::string& name, LocalVar& out) const {
  return resolveLocalIn(scopes_, name, out);
}

// ------------------------------------------------------------------- upvalues

int Compiler::resolveFromFrame(Bytecode& proto, std::unordered_map<std::string, int>& names,
                               FuncState* parent, const std::string& name) {
  // The outermost function has nothing around it to capture from.
  if (!parent) return -1;

  auto existing = names.find(name);
  if (existing != names.end()) return existing->second;

  UpvalDesc descriptor;
  LocalVar local;
  if (resolveLocalIn(parent->scopes, name, local)) {
    descriptor = UpvalDesc{true, local.slot, local.boxed};
  } else {
    int outer = resolveFromFrame(parent->bc, parent->upvalueNames, parent->enclosing, name);
    if (outer < 0) return -1;
    descriptor = UpvalDesc{false, outer, parent->bc.upvalues[static_cast<size_t>(outer)].boxed};
  }

  proto.upvalues.push_back(descriptor);
  const int index = static_cast<int>(proto.upvalues.size()) - 1;
  names[name] = index;
  return index;
}

int Compiler::resolveUpvalue(const std::string& name) {
  return resolveFromFrame(bc_, currentUpvalueNames_,
                          funcStack_.empty() ? nullptr : &funcStack_.back(), name);
}

void Compiler::declareGlobal(const std::string& name, bool isImmutable) {
  if (isImmutable) {
    globalConsts_.insert(name);
  } else {
    globalConsts_.erase(name);
  }
}

const EnumMember* Compiler::checkCaseLabelName(const std::string& name, int line, int col) {
  // A label that is a bare name must be a fixed value, so the binding has to be
  // immutable. A `const`/`let` local of the current frame qualifies; so does a
  // `const`/`let` local of an enclosing function (the label captures it as an
  // upvalue) and a top-level `const` (its slot is a global that never changes
  // after its declaration is hoisted). Anything else -- a `var`, an unknown
  // name -- is rejected rather than silently compiling to a mutable read.
  LocalVar local;
  if (resolveLocal(name, local)) {
    if (local.isImmutable) return nullptr;
    fail("a 'case' label name must be an immutable 'const' or 'let' binding", line, col);
  }
  for (FuncState* frame = funcStack_.empty() ? nullptr : &funcStack_.back(); frame != nullptr;
       frame = frame->enclosing) {
    if (resolveLocalIn(frame->scopes, name, local)) {
      if (local.isImmutable) return nullptr;
      fail("a 'case' label name must be an immutable 'const' or 'let' binding", line, col);
    }
  }
  if (globalConsts_.find(name) != globalConsts_.end()) return nullptr;
  // A declared but mutable global (`var`, `fn`, an import alias) shadows the
  // bare enum member, so the label is not a fixed value and is rejected rather
  // than silently resolving to the member.
  if (declaredGlobals_.find(name) != declaredGlobals_.end()) {
    fail("a 'case' label name must be an immutable 'const' or 'let' binding", line, col);
  }
  // A bare enum member is a fixed value too (PHASE 6.9). A declared binding
  // shadows it, which is why the lookups above run first.
  std::string reason;
  if (const EnumMember* member = lookupBareEnumMember(name, reason)) return member;
  if (!reason.empty()) fail(reason, line, col);
  fail("a 'case' label name must be an immutable 'const' or 'let' binding, or an enum member",
       line, col);
}

// --------------------------------------------------------------- type checks

void Compiler::declareGlobalType(const std::string& name, const TypeRef& type) {
  // A declaration re-binds the name, so a narrowing recorded for the previous
  // binding no longer describes it.
  narrowing_.globals.erase(name);
  if (type.isPresent()) {
    globalTypes_[name] = type;
  } else {
    globalTypes_.erase(name);
  }
}

bool Compiler::lookupGlobalType(const std::string& name, TypeRef& out) const {
  auto found = globalTypes_.find(name);
  if (found == globalTypes_.end()) return false;
  out = found->second;
  return true;
}

// A value of type `from` may be stored in a slot of type `to` when either side
// is unknown/`any`, when the types match, or when `from` is `int` widening to
// `float`. `nil` only fits a nullable target. This is the single place the
// assignment rule lives, shared by declarations, plain assignments and
// parameters: it asks `assignError` for the verdict and reports it.
void Compiler::checkAssignable(const TypeRef& from, const TypeRef& to, const std::string& context,
                               int line, int col) {
  std::string error = assignError(from, to, context);
  if (!error.empty()) fail(error, line, col);
}

// The hint that turns a rejected nullable value into something actionable: a
// plain target can name its own nullable spelling, a union cannot, so it offers
// both. Shared by the `nil` case and the nullable-source case so the two
// cannot drift apart.
static std::string nullableHint(const TypeRef& to) {
  if (to.isUnion()) return "a nullable value is not allowed here (add '| nil' or '?')";
  return "a nullable value is not allowed here (use '" + to.name + "?')";
}

// The assignment rule as a message ("" means the assignment is allowed). It
// covers unions by recursion, so the plain and the union cases are one rule
// rather than two that can disagree.
std::string Compiler::assignError(const TypeRef& from, const TypeRef& to,
                                  const std::string& context) const {
  if (!to.isPresent() || !from.isPresent()) return "";  // any / unknown
  if (to.name == "any" || from.name == "any") return "";

  // `void` is a return-only type: it is never a value, so nothing can be
  // stored into it and a `void` expression cannot be used where a value is
  // expected (PHASE 6.6 maps it to C's `void`).
  if (to.name == "void") {
    return "cannot store a value into '" + describeType(to) + "' in " + context +
           ": 'void' is only a return type";
  }
  if (from.name == "void") {
    return "cannot use a 'void' expression as a value in " + context;
  }

  // `nil` fits any nullable target, whatever its type. It is also the NULL of
  // the FFI pointer types, so it is assignable to `ptr`/`cstring` even when the
  // annotation is not written nullable (`native fn free(p: ptr); free(nil);`).
  if (from.name == "nil") {
    if (to.nullable || isPointerTypeName(to.name) || to.isCallback()) return "";
    return "cannot assign 'nil' to '" + describeType(to) + "' in " + context + ": " +
           nullableHint(to);
  }

  // A nullable value needs a nullable target, union or not: the `?` of one
  // alternative does not cover the whole union, so this is decided before the
  // members are probed.
  if (from.nullable && !to.nullable) {
    return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " +
           context + ": " + nullableHint(to);
  }

  // Union source (PHASE 6.7.4): every alternative must fit the target, so a
  // value read out of the union never surprises the destination. The rejection
  // names the union as a whole: no single member is what the caller wrote.
  if (from.isUnion()) {
    for (const std::string& member : from.members()) {
      if (assignError(TypeRef{member, from.nullable}, to, context).empty()) continue;
      return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " +
             context;
    }
    return "";
  }

  // Union target: the value may take any alternative, so it fits when it fits
  // at least one.
  if (to.isUnion()) {
    TypeRef plain = from;
    plain.nullable = false;
    for (const std::string& member : to.members()) {
      if (assignError(plain, TypeRef{member, false}, context).empty()) return "";
    }
    return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " + context;
  }

  // A Oskel function is the value behind a callback (`fn(int, int): int`): any
  // function is accepted, because the trampoline marshals the arguments at run
  // time against the declared signature. The exact arity/types are checked when
  // the callback is invoked, not here.
  if (to.isCallback() && from.name == "function") return "";
  if (from.isCallback() && to.name == "function") return "";

  // An enum is its own compile-time type (PHASE 6.9), although its value is an
  // `int` at run time. Only the same enum is assignable, so mixing two enums
  // -- or an enum and a plain int -- is a mistake the compiler can catch. The
  // value can be turned into an int explicitly with `int(...)`.
  if (isEnumTypeName(from.name) || isEnumTypeName(to.name)) {
    if (from.name == to.name) return "";
    if (isEnumTypeName(from.name) && isEnumTypeName(to.name)) {
      return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " +
             context + ": different enum types";
    }
    return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " +
           context + ": an enum value is not an int (convert it explicitly with 'int(...)')";
  }

  if (from.name == to.name) {
    // A bare generic name is the unknown instantiation, like `any`; an explicit
    // one is checked argument by argument (`Box<int>` is not `Box<string>`).
    if (from.typeArgs.empty() || to.typeArgs.empty()) return "";
    if (from.typeArgs.size() != to.typeArgs.size()) {
      return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " +
             context + ": different generic arity";
    }
    for (std::size_t i = 0; i < to.typeArgs.size(); ++i) {
      if (!assignError(from.typeArgs[i], to.typeArgs[i], context).empty()) {
        return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " +
               context;
      }
    }
    return "";
  }

  // A class instance is a plain map at run time, but its declared hierarchy is
  // still known: a child fits a base class and any interface its base (or the
  // child itself) implements. Method dispatch stays dynamic.
  auto ancestors = classAncestors_.find(from.name);
  if (ancestors != classAncestors_.end() &&
      std::find(ancestors->second.begin(), ancestors->second.end(), to.name) !=
          ancestors->second.end()) {
    return "";
  }
  auto interfaces = classInterfaces_.find(from.name);
  if (interfaces != classInterfaces_.end() &&
      std::find(interfaces->second.begin(), interfaces->second.end(), to.name) !=
          interfaces->second.end()) {
    return "";
  }

  // FFI pointers (PHASE 6.6): a `cstring` is also a `ptr` (upcast to `void*`);
  // the reverse needs an explicit cast, so it is not implicit. A Oskel `string`
  // is not assignable to `cstring`: `cstring` is an owned handle, so binding a
  // string to it would leave a dangling pointer once the string is collected.
  // Passing a string as a `cstring` *argument* is allowed instead, because the
  // string stays alive for the whole call (see `checkNativeCall`).
  if (from.name == "cstring" && to.name == "ptr") return "";

  // Every integer spelling is one numeric family at compile time (the runtime
  // holds an `int64`), so `int`, the fixed-width types, `uint` and `size_t`
  // are mutually assignable.
  if (isIntegerTypeName(from.name) && isIntegerTypeName(to.name)) return "";

  // Numeric widening follows Java: int -> float -> double. Narrowing
  // (double -> float, float -> int) is not implicit; use an explicit conversion.
  if (isIntegerTypeName(from.name) && (to.name == "float" || to.name == "double")) return "";
  if (from.name == "float" && to.name == "double") return "";

  return "cannot assign '" + describeType(from) + "' to '" + describeType(to) + "' in " +
         context;
}

// One argument against one parameter, shared by a `native fn` call and a user
// function call so the two cannot drift apart. A Oskel `string` is
// NUL-terminated and stays alive for the whole call, so it is a valid
// `const char *` *argument* even though it is not assignable to an owned
// `cstring` binding (see `checkAssignable`).
void Compiler::checkArgumentAssignable(const TypeRef& argument, const TypeRef& param,
                                       const std::string& context, int line, int col) {
  if (param.name == "cstring" && argument.name == "string" && !argument.nullable) return;
  checkAssignable(argument, param, context, line, col);
}

// A `native fn` declares the arity and the argument types the host function
// expects. The check is best-effort: an unannotated parameter means the
// argument is not checked, so a native with a loose signature still compiles.
void Compiler::checkNativeCall(const std::string& name, const NativeSig& sig,
                               const NativeCallArgs& args, int line, int col) {
  const bool variadic = !sig.params.empty() && sig.params.back().variadic;
  // A C variadic (`extern "C" fn printf(fmt: cstring, ...): int`) takes its
  // named parameters and then any number of extra arguments, which C promotes
  // and consumes at run time, so the call site checks only that the fixed
  // prefix is present and never type-checks the tail.
  const bool cVariadic = sig.cVariadic;
  // A variadic native accepts `params.size() - 1` or more arguments; the extras
  // are checked against the variadic parameter's element type.
  const size_t required = sig.params.size() - (variadic ? 1 : 0);
  const bool arityOk = variadic   ? args.types.size() >= required
                       : cVariadic ? args.types.size() >= sig.params.size()
                                   : args.types.size() == required;
  if (!arityOk) {
    fail("'" + name + "' expects " + std::to_string(required) + " argument" +
             (required == 1 ? "" : "s") + (variadic || cVariadic ? " or more" : "") + ", got " +
             std::to_string(args.types.size()),
         line, col);
  }
  const size_t checked = cVariadic ? std::min(args.types.size(), sig.params.size())
                                   : args.types.size();
  for (size_t i = 0; i < checked; ++i) {
    // Arguments past the fixed parameters all bind the variadic element type.
    const size_t slot = i < required ? i : sig.params.size() - 1;
    const TypeRef& param = sig.params[slot].type;
    if (!param.isPresent()) continue;
    checkArgumentAssignable(args.types[i], param,
                            "argument " + std::to_string(i + 1) + " of '" + name + "'",
                            args.lines[i], args.cols[i]);
  }
}

// Checks a direct call to a user-declared function against its parameter
// list: the arity must match, and each argument must be assignable to the
// matching parameter. This is the user-function counterpart of
// `checkNativeCall`, and it exists because a parameter's annotation used to be
// erased without ever being compared to an argument — `fn f(x: int) {}` then
// accepted `f("s")` and failed only when the body touched `x`.
//
// The check is deliberately conservative, because the signature table is keyed
// by name and a function is a first-class value:
//   * A parameter with no annotation, or typed `any`, is not checked, so the
//     dynamic style keeps compiling.
//   * A `...` variadic parameter accepts any count from `params.size() - 1` up;
//     the extras are checked against the element type.
//   * A parameter typed as a callback (`fn(int): int`) accepts any function
//     value, exactly like `checkAssignable`'s callback rule.
// It never rejects a call whose callee the table does not know: an indirect
// call (`let g = f; g(...)`) and a reassigned name both fall through to the
// run-time guard, which keeps the exact `f() expects N argument(s)` message.
bool Compiler::inferGenericBindings(const std::vector<std::string>& typeParams,
                                    const std::vector<Param>& params,
                                    const std::vector<TypeRef>& explicitArgs,
                                    const NativeCallArgs& args,
                                    std::unordered_map<std::string, TypeRef>& bindings) const {
  bindings.clear();
  if (typeParams.empty()) return true;
  if (!explicitArgs.empty()) {
    if (explicitArgs.size() != typeParams.size()) return false;
    for (std::size_t i = 0; i < typeParams.size(); ++i) {
      bindings[typeParams[i]] = explicitArgs[i];
    }
    return true;
  }
  if (params.empty()) return true;
  const bool variadic = !params.empty() && params.back().variadic;
  const std::size_t required = params.size() - (variadic ? 1 : 0);
  for (std::size_t i = 0; i < args.types.size(); ++i) {
    const std::size_t slot = (variadic && i >= required) ? params.size() - 1 : i;
    if (slot >= params.size()) break;
    const TypeRef& param = params[slot].type;
    if (!param.isPresent()) continue;
    if (!unifyType(param, args.types[i], typeParams, bindings)) return false;
  }
  return true;
}

void Compiler::checkUserCall(const std::string& name, const std::vector<Param>& params,
                             const std::vector<std::string>& typeParams,
                             const std::vector<TypeRef>& typeArgs, const NativeCallArgs& args,
                             int line, int col) {
  const bool variadic = !params.empty() && params.back().variadic;
  const std::size_t required = params.size() - (variadic ? 1 : 0);
  const std::size_t got = args.types.size();
  const bool arityOk = variadic ? got >= required : got == required;
  if (!arityOk) {
    fail(name + "() expects " + std::to_string(required) + " argument" +
             (required == 1 ? "" : "s") + (variadic ? " or more" : "") + ", got " +
             std::to_string(got),
         line, col);
  }

  TypeBindings bindings;
  if (typeParams.empty()) {
    if (!typeArgs.empty()) {
      fail("'" + name + "' is not generic; remove the type arguments", line, col);
    }
  } else {
    if (!typeArgs.empty() && typeArgs.size() != typeParams.size()) {
      fail("'" + name + "' expects " + std::to_string(typeParams.size()) + " type argument" +
               (typeParams.size() == 1 ? "" : "s") + ", got " + std::to_string(typeArgs.size()),
           line, col);
    }
    if (!inferGenericBindings(typeParams, params, typeArgs, args, bindings)) {
      fail("cannot infer the type arguments of '" + name +
               "': the arguments disagree; write them explicitly",
           line, col);
    }
    for (const std::string& param : typeParams) {
      if (bindings.find(param) == bindings.end()) {
        fail("cannot infer type parameter '" + param + "' of '" + name + "'; write '" + name +
                 "<...>(...)' explicitly",
             line, col);
      }
    }
  }

  // Every supplied argument is checked; for a variadic call the extras all bind
  // the element type of the last parameter. A generic parameter is replaced by
  // the type inferred (or written) at this call site.
  for (std::size_t i = 0; i < got; ++i) {
    const std::size_t slot = (variadic && i >= required) ? params.size() - 1 : i;
    TypeRef param = substituteType(params[slot].type, bindings);
    if (!param.isPresent()) continue;
    checkArgumentAssignable(args.types[i], param,
                            "argument " + std::to_string(i + 1) + " of '" + name + "'",
                            args.lines[i], args.cols[i]);
  }
}

TypeRef Compiler::inferUserCallReturn(const CallExpr& call, const std::string& name) const {
  auto returns = functionReturnTypes_.find(name);
  if (returns == functionReturnTypes_.end()) return TypeRef{};
  auto params = functionParams_.find(name);
  auto typeParams = functionTypeParams_.find(name);
  if (params == functionParams_.end() || typeParams == functionTypeParams_.end() ||
      typeParams->second.empty()) {
    return returns->second;
  }
  TypeBindings bindings;
  if (!inferGenericBindings(typeParams->second, params->second, call.typeArgs,
                            captureCallArgs(call), bindings)) {
    return TypeRef{};
  }
  for (const std::string& param : typeParams->second) {
    if (bindings.find(param) == bindings.end()) return TypeRef{};
  }
  return substituteType(returns->second, bindings);
}

TypeRef Compiler::inferStructLiteralType(const StructLitExpr& literal) const {
  TypeRef result{literal.typeName, false};
  auto typeParams = structTypeParams_.find(literal.typeName);
  if (typeParams == structTypeParams_.end() || typeParams->second.empty()) return result;
  if (!literal.typeArgs.empty()) {
    result.typeArgs = literal.typeArgs;
    return result;
  }
  auto fields = structDefs_.find(literal.typeName);
  if (fields == structDefs_.end()) return TypeRef{};
  TypeBindings bindings;
  for (const StructLitEntry& entry : literal.entries) {
    const StructField* field = nullptr;
    for (const StructField& candidate : fields->second) {
      if (candidate.name == entry.name) {
        field = &candidate;
        break;
      }
    }
    if (field == nullptr || !field->type.isPresent()) continue;
    if (!unifyType(field->type, inferExprType(*entry.value), typeParams->second, bindings)) {
      return TypeRef{};
    }
  }
  for (const std::string& param : typeParams->second) {
    auto found = bindings.find(param);
    if (found == bindings.end()) return TypeRef{};
    result.typeArgs.push_back(found->second);
  }
  return result;
}

// Infers the type of every argument of `call` and records its position. The
// types must be captured while the call site's scopes are open, because a
// qualified call to a module's native export is checked later, at flush time.
NativeCallArgs Compiler::captureCallArgs(const CallExpr& call) const {
  NativeCallArgs captured;
  captured.types.reserve(call.args.size());
  captured.lines.reserve(call.args.size());
  captured.cols.reserve(call.args.size());
  for (const ExprPtr& arg : call.args) {
    captured.types.push_back(inferExprType(*arg));
    captured.lines.push_back(arg->line);
    captured.cols.push_back(arg->col);
  }
  return captured;
}

// Resolves `name` the way a variable read does and returns its native
// signature when the binding is a `native fn`. The scopes of the function
// being compiled come first, then every enclosing frame, innermost first: the
// first binding wins, so a local or an upvalue that shadows a native name is a
// different function and yields null. A name with no local binding is a
// global, which is a native when it was declared as one.
const NativeSig* Compiler::nativeSigFor(const std::string& name) const {
  auto declared = nativeSigs_.find(name);
  const NativeSig* sig = declared == nativeSigs_.end() ? nullptr : &declared->second;

  LocalVar local;
  if (resolveLocalIn(scopes_, name, local)) return local.isNative ? sig : nullptr;
  for (auto frame = funcStack_.rbegin(); frame != funcStack_.rend(); ++frame) {
    if (resolveLocalIn(frame->scopes, name, local)) return local.isNative ? sig : nullptr;
  }
  return sig;
}

// Records that the current proto uses the host binding `name` (PHASE 7f.2). The
// AOT backend reads the list to reject a use it has no stub for; the hosted
// engine ignores it. Idempotent per proto.
void Compiler::recordNativeUse(const std::string& name) {
  for (const std::string& seen : bc_.nativeUses) {
    if (seen == name) return;
  }
  bc_.nativeUses.push_back(name);
}

// Records a qualified access to a module's native export (`std.math.pow`),
// which reads the module table with `GETTABLE` and so leaves no `GETGLOBAL` for
// the lowerer to notice. The access is queued and resolved by
// `flushModuleNativeUses` once the whole chunk is compiled, so a hoisted
// function that reads the export before its `import` statement is compiled is
// still caught. Recording here (rather than loading the module now) keeps the
// module bodies compiling in source order. When the access is the callee of a
// call, `callArgs` carries the argument types captured at the call site, so the
// resolved signature is checked there.
void Compiler::recordModuleNativeUse(const MemberExpr& member, const NativeCallArgs* callArgs,
                                     int line, int col) {
  std::string root;
  std::vector<std::string> members;
  if (!flattenMemberPath(member, root, members)) return;
  PendingModuleUse use;
  use.root = std::move(root);
  use.members = std::move(members);
  use.line = line;
  use.col = col;
  if (callArgs != nullptr) {
    use.isCall = true;
    use.callArgs = *callArgs;
  }
  pendingModuleUses_.push_back(std::move(use));
}

// Splits a member chain (`root` plus `members`) into the imported module it
// names and the export member. The binding path is the longest prefix of
// {root} + members that names an imported module, and exactly one member must
// follow it: `std.math.pow` (root "std", members {"math","pow"}) yields
// ("std.math", "pow"); an alias (`m.pow`, root "m") yields ("std.math", "pow").
bool Compiler::moduleExportOf(const std::string& root, const std::vector<std::string>& members,
                              std::string& modulePath, std::string& member) const {
  if (moduleByBindingPath_.empty()) return false;
  std::string path = root;
  std::string foundModule;
  std::size_t foundConsumed = 0;
  bool found = false;
  auto it = moduleByBindingPath_.find(path);
  if (it != moduleByBindingPath_.end()) {
    found = true;
    foundModule = it->second;
  }
  for (std::size_t i = 0; i < members.size(); ++i) {
    path += ".";
    path += members[i];
    it = moduleByBindingPath_.find(path);
    if (it != moduleByBindingPath_.end()) {
      found = true;
      foundModule = it->second;
      foundConsumed = i + 1;
    }
  }
  // The export is the single member right after the module's binding path.
  if (!found || members.size() - foundConsumed != 1) return false;
  modulePath = foundModule;
  member = members.back();
  return true;
}

// Resolves every queued module-export access against the loaded modules and
// records the ones that name a native export as a use on the current proto,
// checking a call site against the propagated signature (PHASE 7f.2). Runs once
// the whole chunk is compiled, when every import has been loaded.
void Compiler::flushModuleNativeUses() {
  for (const PendingModuleUse& use : pendingModuleUses_) {
    std::string path;
    std::string member;
    if (!moduleExportOf(use.root, use.members, path, member)) continue;
    auto module = loadedModules_.find(path);
    if (module == loadedModules_.end()) continue;
    auto sig = module->second.nativeSigs.find(member);
    if (sig == module->second.nativeSigs.end()) continue;
    // The export is a `native fn`: it is a use of a host binding, and a call to
    // it is checked against the module's recorded signature, so a qualified call
    // fails at compile time exactly like the direct form (arity and argument
    // types), instead of reaching a nil at run time.
    recordNativeUse(member);
    if (use.isCall) {
      checkNativeCall(path + "." + member, sig->second, use.callArgs, use.line, use.col);
    }
  }
  // A qualified read of a deprecated export is the same warning the direct form
  // gives, so `m.old()` cannot slip through the module boundary. The member is
  // resolved against the module's public deprecations, which `importModule`
  // carried beside its symbols.
  for (const PendingModuleUse& use : pendingModuleUses_) {
    std::string path;
    std::string member;
    if (!moduleExportOf(use.root, use.members, path, member)) continue;
    auto module = loadedModules_.find(path);
    if (module == loadedModules_.end()) continue;
    auto deprecation = module->second.deprecated.find(member);
    if (deprecation == module->second.deprecated.end()) continue;
    warnDeprecated(member, use.line, use.col, deprecation->second);
  }
  pendingModuleUses_.clear();
}

// A read that resolved to a global at the use site may name a wildcard or
// selective import that is only recorded once its `import` statement is
// compiled. Resolving the queue here, after every import has loaded, reports a
// deprecated export no matter where the `import` sits in the file.
void Compiler::flushDeferredDeprecations() {
  for (const PendingGlobalRead& use : pendingGlobalReads_) {
    auto binding = importedNames_.find(use.name);
    if (binding == importedNames_.end() || binding->second.kind != ImportBinding::Kind::Name) {
      continue;
    }
    auto module = loadedModules_.find(binding->second.module);
    if (module == loadedModules_.end()) continue;
    auto deprecation = module->second.deprecated.find(use.name);
    if (deprecation == module->second.deprecated.end()) continue;
    warnDeprecated(use.name, use.line, use.col, deprecation->second);
  }
  pendingGlobalReads_.clear();
}

// Records a non-fatal diagnostic (PHASE 6.7.5).
void Compiler::warn(const std::string& message, int line, int col) {
  warnings_.push_back(Warning{message, line, col});
}

// Whether a call to `name` must use its result (PHASE 6.7.5). Resolution
// mirrors `nativeSigFor`: a local or upvalue binding shadows the name and
// carries its own flag, so a shadowing non-mustUse function disables the check.
bool Compiler::mustUseFor(const std::string& name) const {
  LocalVar local;
  if (resolveLocalIn(scopes_, name, local)) return local.isMustUse;
  for (auto frame = funcStack_.rbegin(); frame != funcStack_.rend(); ++frame) {
    if (resolveLocalIn(frame->scopes, name, local)) return local.isMustUse;
  }
  auto sig = nativeSigs_.find(name);
  if (sig != nativeSigs_.end() && sig->second.mustUse) return true;
  return mustUseGlobals_.count(name) != 0;
}

// A call used as a statement discards its result (PHASE 6.7.5). When the callee
// is a `@MustUse` function, the discard is a warning, not an error, so the
// program still runs. `_ = f();` is an assignment, so it does not come here.
void Compiler::checkDiscardedCall(const Expr& expr) {
  const auto* call = std::get_if<CallExpr>(&expr.node);
  if (!call || !call->callee) return;
  const auto* callee = std::get_if<VariableExpr>(&call->callee->node);
  if (!callee) return;
  if (!mustUseFor(callee->name)) return;
  warn("the result of '@MustUse' function '" + callee->name +
           "' is discarded; assign it to '_' to acknowledge",
       expr.line, expr.col);
}

// The `@Deprecated` state of a read of `name`. Mirrors `mustUseFor`: a local or
// upvalue that shadows the name is a different function and carries its own
// flag, so the check is skipped for it. A native is in `deprecatedGlobals_`
// too, so it needs no separate signature lookup.
Deprecation Compiler::deprecationFor(const std::string& name) const {
  LocalVar local;
  if (resolveLocalIn(scopes_, name, local)) return local.deprecation;
  for (auto frame = funcStack_.rbegin(); frame != funcStack_.rend(); ++frame) {
    if (resolveLocalIn(frame->scopes, name, local)) return local.deprecation;
  }
  auto found = deprecatedGlobals_.find(name);
  return found == deprecatedGlobals_.end() ? Deprecation{} : found->second;
}

// A use of a `@Deprecated` function is a warning, never an error, so a program
// that would have run still runs and keeps its exit code (docs/language.md
// §4.6). The body of a deprecated function reading its own name is recursion,
// not a use the author can remove, so it is skipped.
void Compiler::warnDeprecated(const std::string& name, int line, int col, Deprecation deprecation) {
  for (const std::string& compiling : deprecatedBodies_) {
    if (compiling == name) return;
  }
  if (deprecation.forRemoval) {
    warn("function '" + name + "' is deprecated and will be removed", line, col);
    return;
  }
  warn("function '" + name + "' is deprecated", line, col);
}

void Compiler::clearFunctionFlags(const std::string& name) {
  auto clear = [&](std::vector<Scope>& scopes) -> bool {
    for (auto scope = scopes.rbegin(); scope != scopes.rend(); ++scope) {
      auto binding = scope->vars.find(name);
      if (binding == scope->vars.end()) continue;
      binding->second.isMustUse = false;
      binding->second.deprecation = Deprecation{};
      return true;
    }
    return false;
  };
  if (clear(scopes_)) return;
  for (auto frame = funcStack_.rbegin(); frame != funcStack_.rend(); ++frame) {
    if (clear(frame->scopes)) return;
  }
  mustUseGlobals_.erase(name);
  deprecatedGlobals_.erase(name);
}

void Compiler::checkFieldAssign(const MemberExpr& member, const AssignExpr& assign) {
  if (assign.op != Tok::Eq) return;  // compound results are not tracked statically
  if (!member.object) return;
  // Only a class field has a declared type. The receiver's type has to be known
  // statically: a local or global binding with an annotation, `self` inside a
  // method, or a constructor call.
  TypeRef objectType = inferExprType(*member.object);
  if (!objectType.isPresent() || objectType.nullable || objectType.isUnion()) return;
  auto found = classDefs_.find(objectType.name);
  if (found == classDefs_.end()) return;
  for (const StructField& field : found->second) {
    if (field.name != member.name) continue;
    if (field.type.isPresent()) {
      checkAssignable(inferExprType(*assign.value), field.type,
                      "field '" + member.name + "' of class '" + objectType.name + "'",
                      assign.value->line, assign.value->col);
    }
    return;
  }
  // A method is a map field holding a closure, so an assignment would otherwise
  // replace it with any value and the method would vanish in silence. The
  // replacement must be a function of the declared arity: a method's body reads
  // its parameters positionally, so a different count is a latent crash.
  auto methods = classMethodDefs_.find(objectType.name);
  if (methods == classMethodDefs_.end()) return;
  for (const ClassMethodSig& method : methods->second) {
    if (method.name != member.name) continue;
    checkMethodReassign(objectType.name, method, assign);
    return;
  }
  // Not a declared field: a class instance is a map, so adding a new key is
  // allowed (unlike a struct literal, which must name every declared field).
  // A name close to a declared one is far more likely a typo than a deliberate
  // new key, and the typo would silently add a field while every read of the
  // real one keeps returning its old value, so it is reported as a warning.
  std::string closest = closestDeclaredName(member.name, found->second);
  if (!closest.empty()) {
    warn("'" + member.name + "' is not a field of class '" + objectType.name +
             "' (did you mean '" + closest + "'?); the assignment adds a new key",
         assign.target->line, assign.target->col);
  }
}

std::string Compiler::closestDeclaredName(const std::string& name,
                                          const std::vector<StructField>& fields) {
  std::string best;
  size_t bestDistance = 0;
  for (const StructField& field : fields) {
    const size_t distance = editDistance(name, field.name);
    // Only a near miss is worth reporting: two edits apart at most, and never
    // the name itself (which the caller already ruled out as a field).
    if (distance == 0 || distance > 2) continue;
    if (best.empty() || distance < bestDistance) {
      best = field.name;
      bestDistance = distance;
    }
  }
  return best;
}

size_t Compiler::editDistance(const std::string& a, const std::string& b) {
  std::vector<size_t> previous(b.size() + 1);
  std::vector<size_t> current(b.size() + 1);
  for (size_t j = 0; j <= b.size(); ++j) previous[j] = j;
  for (size_t i = 1; i <= a.size(); ++i) {
    current[0] = i;
    for (size_t j = 1; j <= b.size(); ++j) {
      const size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
      current[j] = std::min({previous[j] + 1, current[j - 1] + 1, previous[j - 1] + cost});
    }
    previous.swap(current);
  }
  return previous[b.size()];
}

void Compiler::checkMethodReassign(const std::string& className, const ClassMethodSig& method,
                                  const AssignExpr& assign) {
  const std::string context = "method '" + method.name + "' of class '" + className + "'";
  // A lambda written at the assignment site is checked directly: its arity is
  // known even though its type is not, and a method body reads its parameters
  // positionally.
  if (const auto* lambda = std::get_if<LambdaExpr>(&assign.value->node)) {
    if (lambda->isAsync != method.isAsync) {
      fail("cannot replace " + context + " with a " +
               (lambda->isAsync ? "async" : "non-async") + " function",
           assign.value->line, assign.value->col);
    }
    checkMethodArity(method, lambda->params, assign.value->line, assign.value->col, context);
    for (size_t i = 0; i < lambda->params.size() && i < method.params.size(); ++i) {
      if (!method.params[i].type.isPresent() || !lambda->params[i].type.isPresent()) continue;
      checkAssignable(lambda->params[i].type, method.params[i].type,
                      "parameter " + std::to_string(i + 1) + " of " + context,
                      assign.value->line, assign.value->col);
    }
    return;
  }
  // Any other value has to be a function. An unknown type stays accepted: the
  // language is untyped by default, so only a positively known non-function is
  // rejected.
  TypeRef valueType = inferExprType(*assign.value);
  if (!valueType.isPresent() || valueType.nullable || valueType.isUnion()) return;
  if (valueType.name == "function") return;
  fail("cannot assign '" + describeType(valueType) + "' to " + context +
           ": a method is a function and would stop being callable",
       assign.value->line, assign.value->col);
}

void Compiler::checkMethodArity(const ClassMethodSig& method, const std::vector<Param>& params,
                                int line, int col, const std::string& context) {
  const bool variadic = !method.params.empty() && method.params.back().variadic;
  const size_t required = method.params.size() - (variadic ? 1 : 0);
  const bool lambdaVariadic = !params.empty() && params.back().variadic;
  const size_t given = params.size() - (lambdaVariadic ? 1 : 0);
  const bool ok = variadic ? (given >= required || lambdaVariadic)
                           : (given == required && !lambdaVariadic);
  if (ok) return;
  fail("a replacement for " + context + " must take " + std::to_string(required) +
           (variadic ? " or more" : "") + " parameter" + (required == 1 ? "" : "s") + ", got " +
           std::to_string(given),
       line, col);
}

TypeRef Compiler::inferExprType(const Expr& expr) const {
  DepthGuard guard(*this);
  if (const auto* literal = std::get_if<LiteralExpr>(&expr.node)) {
    TypeRef type;
    type.name = literal->value.typeName();  // "nil" for a nil literal
    type.nullable = literal->value.isNil();
    return type;
  }
  // `x++`/`++x` yield the target's type: the update adds one to it, so a
  // numeric target keeps its numeric type.
  if (const auto* update = std::get_if<AssignExpr>(&expr.node)) {
    if (isUpdateOp(update->op)) return inferExprType(*update->target);
  }
  if (const auto* variable = std::get_if<VariableExpr>(&expr.node)) {
    LocalVar local;
    if (resolveLocal(variable->name, local)) {
      auto narrowed = narrowing_.locals.find(local.slot);
      if (narrowed != narrowing_.locals.end()) return narrowed->second;
      return local.type;
    }
    // Inside a method `self` is the instance, captured from the constructor's
    // own `self` binding. It resolves as an upvalue, not as a local of this
    // frame, so the local lookup above misses it; typing it here is what lets
    // `self.field = value` be checked against the field's annotation. A local
    // `self` the user declared in this frame wins (the lookup above), and a
    // global of that name is never what a method's `self` refers to.
    if (variable->name == "self" && !currentOwnerClass_.empty()) {
      return TypeRef{currentOwnerClass_, false};
    }
    auto narrowed = narrowing_.globals.find(variable->name);
    if (narrowed != narrowing_.globals.end()) return narrowed->second;
    TypeRef global;
    if (lookupGlobalType(variable->name, global)) return global;
    return TypeRef{};
  }
  // A struct literal has the struct's own type, so `let p: Point = Point { ... }`
  // is checked like any other annotated binding.
  if (const auto* literal = std::get_if<StructLitExpr>(&expr.node)) {
    return inferStructLiteralType(*literal);
  }
  // `a!!` narrows away the nullability of its operand (PHASE 6.5).
  if (const auto* assertion = std::get_if<NonNullExpr>(&expr.node)) {
    TypeRef inner = inferExprType(*assertion->operand);
    inner.nullable = false;
    return inner;
  }
  // `spawn f()` (PHASE 11.2.2): the factory call yields a Future.
  if (std::get_if<SpawnExpr>(&expr.node) != nullptr) return TypeRef{"Future", false};
  // `yield()` (PHASE 11.2.2): the helper returns nil.
  if (std::get_if<YieldExpr>(&expr.node) != nullptr) return TypeRef{"nil", false};
  // `await f()` (PHASE 11.1): the payload of an async function, recovered from
  // the declaration table. A `Future`-typed operand or an unknown one yields no
  // static type; `compileAwait` is where a non-Future operand is rejected.
  if (const auto* awaited = std::get_if<AwaitExpr>(&expr.node)) {
    if (const auto* call = std::get_if<CallExpr>(&awaited->operand->node)) {
      if (const auto* callee = std::get_if<VariableExpr>(&call->callee->node)) {
        auto found = asyncReturnTypes_.find(callee->name);
        if (found != asyncReturnTypes_.end()) {
          auto typeParams = functionTypeParams_.find(callee->name);
          auto params = functionParams_.find(callee->name);
          if (typeParams == functionTypeParams_.end() || typeParams->second.empty() ||
              params == functionParams_.end()) {
            return found->second;
          }
          TypeBindings bindings;
          if (!inferGenericBindings(typeParams->second, params->second, call->typeArgs,
                                    captureCallArgs(*call), bindings)) {
            return TypeRef{};
          }
          for (const std::string& param : typeParams->second) {
            if (bindings.find(param) == bindings.end()) return TypeRef{};
          }
          return substituteType(found->second, bindings);
        }
      }
    }
    return TypeRef{};
  }
  // `future.cancel()` (PHASE 11.2.5b) reports whether the future was still
  // pending; `then`/`catch` (PHASE 11.2.6) return the chained future.
  if (const auto* call = std::get_if<CallExpr>(&expr.node)) {
    if (const auto* member = std::get_if<MemberExpr>(&call->callee->node)) {
      if (member->object && isFutureType(inferExprType(*member->object))) {
        if (member->name == kAsyncCancelName) return TypeRef{"bool", false};
        if (member->name == kAsyncThenName || member->name == kAsyncCatchName) {
          return TypeRef{"Future", false};
        }
      }
    }
  }
  // `a ?? b`: when `a` is a nullable `T?`, the result is `b`'s type (or a
  // non-null `T`); otherwise it is `a`'s type unchanged.
  if (const auto* binary = std::get_if<BinaryExpr>(&expr.node)) {
    if (binary->op == Tok::QuestionQuestion) {
      TypeRef left = inferExprType(*binary->lhs);
      if (left.isPresent() && left.nullable) {
        TypeRef right = inferExprType(*binary->rhs);
        if (right.isPresent()) return right;
        left.nullable = false;
      }
      return left;
    }
  }
  // `try e` (PHASE 6.7.3): on the error path the function returns immediately,
  // so the value's type on the success path is the operand's. Propagating it
  // keeps `let x: int = try f();` checked when `f` is a declared `native fn`.
  if (const auto* attempt = std::get_if<TryExpr>(&expr.node)) {
    return inferExprType(*attempt->operand);
  }
  // `e catch d` (PHASE 6.7.3, typed in 6.7.4): the result is either the operand
  // or the fallback, so its type is the union of the two. When either side is
  // unknown the result stays unknown, which keeps untyped Oskel functions
  // (`f() catch 0`) unchecked as before.
  if (const auto* caught = std::get_if<CatchExpr>(&expr.node)) {
    TypeRef left = inferExprType(*caught->operand);
    TypeRef right = inferExprType(*caught->fallback);
    if (!left.isPresent() || !right.isPresent()) return TypeRef{};
    return unionOf(left, right);
  }
  // A call to a declared `native fn` has its declared return type, so
  // `let y: float = sqrt(x)` is checked like any other annotated binding.
  if (const auto* call = std::get_if<CallExpr>(&expr.node)) {
    if (const auto* callee = std::get_if<VariableExpr>(&call->callee->node)) {
      if (const NativeSig* sig = nativeSigFor(callee->name)) return sig->returnType;
      // Calling a class name runs its constructor, so the result is an instance
      // of that class (PHASE 6.8). A local of the same name shadows the class,
      // so the binding wins and the call stays untyped, like any other call to
      // a value of unknown type.
      LocalVar local;
      if (classNames_.count(callee->name) != 0 && !resolveLocal(callee->name, local)) {
        return TypeRef{callee->name, false};
      }
      // A user function with a declared return type gives the call a type, so
      // `let c = make(); c.field = ...` is checked against the field's
      // annotation. An unannotated function stays unknown. A generic function's
      // type parameters are substituted from this call site (post-1.0 generics).
      if (!resolveLocal(callee->name, local)) {
        TypeRef inferred = inferUserCallReturn(*call, callee->name);
        if (inferred.isPresent()) return inferred;
      }
    }
  }
  // A field of a statically known instance has the field's declared type, so a
  // chained write (`d.inner.n = ...`) is checked like a direct one.
  if (const auto* member = std::get_if<MemberExpr>(&expr.node)) {
    if (member->safe) return TypeRef{};
    std::string enumName;
    if (resolveEnumMemberPath(*member, enumName) != nullptr) {
      return TypeRef{enumName, false};
    }
    if (!enumName.empty()) return TypeRef{};
    TypeRef objectType = inferExprType(*member->object);
    if (!objectType.isPresent() || objectType.nullable || objectType.isUnion()) return TypeRef{};
    if (const auto* fields = lookupAggregateFields(objectType.name)) {
      for (const StructField& field : *fields) {
        if (field.name != member->name) continue;
        TypeRef fieldType = field.type;
        auto typeParams = structTypeParams_.find(objectType.name);
        if (typeParams != structTypeParams_.end() &&
            typeParams->second.size() == objectType.typeArgs.size()) {
          TypeBindings bindings;
          for (std::size_t i = 0; i < typeParams->second.size(); ++i) {
            bindings[typeParams->second[i]] = objectType.typeArgs[i];
          }
          fieldType = substituteType(fieldType, bindings);
        }
        return fieldType;
      }
    }
  }
  return TypeRef{};  // any other shape: unknown, so no check
}

void Compiler::checkFutureAccess(const Expr& object, int line, int col) const {
  if (!isFutureType(inferExprType(object))) return;
  fail("a Future is opaque; use 'await' to read its value", line, col);
}

// The declared fields of a struct or class, or null when `name` is neither.
const std::vector<StructField>* Compiler::lookupAggregateFields(const std::string& name) const {
  auto structFound = structDefs_.find(name);
  if (structFound != structDefs_.end()) return &structFound->second;
  auto classFound = classDefs_.find(name);
  if (classFound != classDefs_.end()) return &classFound->second;
  return nullptr;
}

bool Compiler::isEnumTypeName(const std::string& name) const {
  return enumNames_.find(name) != enumNames_.end();
}

const EnumMember* Compiler::lookupEnumMember(const std::string& enumName,
                                             const std::string& member) const {
  auto found = enumMembers_.find(enumName);
  if (found == enumMembers_.end()) return nullptr;
  for (const EnumMember& entry : found->second) {
    if (entry.name == member) return &entry;
  }
  return nullptr;
}

const std::vector<EnumMember>* Compiler::lookupEnumMembers(const std::string& enumName) const {
  auto found = enumMembers_.find(enumName);
  return found == enumMembers_.end() ? nullptr : &found->second;
}

std::unordered_map<std::string, Value> Compiler::enumValues() const {
  std::unordered_map<std::string, Value> values;
  for (const auto& entry : enumMembers_) {
    for (const EnumMember& member : entry.second) {
      values[entry.first + "." + member.name] = Value(member.value);
    }
  }
  return values;
}

const EnumMember* Compiler::resolveEnumMemberPath(const MemberExpr& member,
                                                  std::string& enumName) const {
  enumName.clear();
  if (member.safe) return nullptr;
  std::string root;
  std::vector<std::string> members;
  if (!flattenMemberPath(member, root, members) || members.empty()) return nullptr;
  // The last segment is the member; everything before it is the enum type, so
  // `Color.RED` names `Color` and `geom.Color.RED` names `geom.Color`.
  std::string prefix = root;
  for (size_t i = 0; i + 1 < members.size(); ++i) prefix += "." + members[i];
  if (!isEnumTypeName(prefix)) return nullptr;
  enumName = prefix;
  return lookupEnumMember(prefix, members.back());
}

const EnumMember* Compiler::lookupBareEnumMember(const std::string& name,
                                                 std::string& reason) const {
  reason.clear();
  auto owners = enumMemberOwners_.find(name);
  if (owners == enumMemberOwners_.end() || owners->second.empty()) return nullptr;
  if (owners->second.size() > 1) {
    std::string choices;
    for (const std::string& owner : owners->second) {
      if (!choices.empty()) choices += " or ";
      choices += owner + "." + name;
    }
    reason = "'" + name + "' is ambiguous between enum members; write " + choices;
    return nullptr;
  }
  return lookupEnumMember(owners->second.front(), name);
}

// -------------------------------------------------------------------- program

void Compiler::resetChunk(const std::string& name) {
  bytecodeInit(bc_);
  bc_.name = name;
  nextReg_ = 0;
  maxReg_ = 0;
  nextLocal_ = 0;
  maxLocal_ = 0;
  scopes_.clear();
  narrowing_ = NarrowingState{};
  loops_.clear();
  deferStack_.clear();
  funcStack_.clear();
  currentUpvalueNames_.clear();
  currentReturnType_ = TypeRef{};
  currentOwnerClass_.clear();
  lastWasConditionalReturn_ = false;
  inFunction_ = false;
  currentIsAsync_ = false;
  currentAsyncBody_ = false;
  asyncPrelude_ = false;
  currentLine_ = 1;
  currentCol_ = 1;
  moduleBody_ = false;
  modulePath_.clear();
  moduleImportNames_.clear();
  loadingStack_.clear();
  pendingModuleUses_.clear();
  pendingGlobalReads_.clear();
  deprecatedBodies_.clear();
  declaredGlobals_.clear();
  warnings_.clear();
}

void Compiler::clearSession() {
  narrowing_ = NarrowingState{};
  globalConsts_.clear();
  userGlobals_.clear();
  globalTypes_.clear();
  structDefs_.clear();
  classNames_.clear();
  classDefs_.clear();
  classMethodDefs_.clear();
  classAncestors_.clear();
  classInterfaces_.clear();
  classInfos_.clear();
  enumNames_.clear();
  enumMembers_.clear();
  enumMemberOwners_.clear();
  nativeSigs_.clear();
  functionReturnTypes_.clear();
  asyncReturnTypes_.clear();
  asyncPrelude_ = false;
  asyncPreludeEmitted_ = false;
  functionParams_.clear();
  functionTypeParams_.clear();
  structTypeParams_.clear();
  externSignatures_.clear();
  mustUseGlobals_.clear();
  deprecatedGlobals_.clear();
  loadedModules_.clear();
  materializedModules_.clear();
  namespaces_.clear();
  importedNames_.clear();
  moduleByBindingPath_.clear();
}

Bytecode Compiler::compile(const StmtPtr& program) {
  clearSession();
  resetChunk();
  return compileTopLevelBody(program);
}

std::vector<std::string> Compiler::loadedModulePaths() const {
  std::vector<std::string> paths;
  paths.reserve(loadedModules_.size());
  for (const auto& entry : loadedModules_) paths.push_back(entry.first);
  return paths;
}

// The shared body of `compile` and `compileLoaded`: compiles a program in the
// global scope (its `let`s are globals) with the session state the caller has
// already set up. The caller owns `resetChunk`/`clearSession` and the import
// loader, so the two entry points differ only in what session they present.
Bytecode Compiler::compileTopLevelBody(const StmtPtr& program) {
  if (!program) fail("empty program", 1, 1);

  // The main chunk uses the global scope: its `let`s are globals, as in the
  // interpreter (and so the REPL keeps definitions between entries).
  scopes_.push_back(Scope{});
  if (stmtContainsAsync(*program)) compileAsyncPrelude();
  if (const auto* block = std::get_if<BlockStmt>(&program->node)) {
    // Register the struct shapes first so a hoisted function (compiled next)
    // can already build a literal.
    registerStructDecls(*block);
    registerClassDecls(*block);
    // Enums are metadata too: a hoisted function that reads `Color.RED` must
    // find the members, and a bare member must lose to a declared binding.
    registerEnumDecls(*block);
    // Imported enums are metadata as well, and a hoisted function may use one
    // before the `import` statement is compiled (PHASE 6.9 across modules).
    registerImportedEnums(*block);
    // Imported struct shapes are the same kind of metadata: a literal of an
    // imported struct must be validated before the `import` is compiled.
    registerImportedStructs(*block);
    registerDeclaredGlobals(*block);
    // Register native signatures too: a hoisted function may call one and must
    // be checked against its signature.
    registerNativeDecls(*block);
    // Register the top-level `const` names, so a hoisted function's `case`
    // label that names one is accepted even when the declaration comes later.
    registerGlobalConstDecls(*block);
    // Register `@MustUse` flags as well, for the same reason: a hoisted
    // function is compiled before the declarations that follow it.
    registerMustUseDecls(*block);
    // `@Deprecated` reads are checked the same way, including a native declared
    // later in the file.
    registerDeprecatedDecls(*block);
    // Register the module binding paths, so a hoisted function that reads a
    // module's native export (`std.math.pow`) is recognised before the `import`
    // statement is compiled (PHASE 7f.2).
    registerImportBindings(*block);
    // Top-level function declarations are hoisted, like `execBlock` does in
    // the interpreter, so a call can appear before the declaration. An
    // `extern "C"` block is hoisted too: its declarations are natives, and a
    // hoisted function may call one, so the binding must exist regardless of
    // where the block appears in the file.
    for (const auto& child : block->stmts) {
      if (!child) continue;
      if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        compileFnDecl(*fn, child->line, child->col);
      } else if (const auto* ext = std::get_if<ExternBlockStmt>(&child->node)) {
        compileExternBlock(*ext, child->line, child->col);
      }
    }
    for (const auto& child : block->stmts) {
      if (!child) continue;
      if (std::holds_alternative<FnDeclStmt>(child->node)) continue;
      if (std::holds_alternative<ExternBlockStmt>(child->node)) continue;
      compileStmt(*child);
    }
  } else {
    compileStmt(*program);
  }

  // Every import has now been loaded, so resolve the queued qualified accesses
  // to module native exports and record the ones that name a `native fn` on the
  // chunk's proto (PHASE 7f.2).
  flushModuleNativeUses();
  // The same point resolves a read that named a deprecated export through a
  // wildcard/selective import.
  flushDeferredDeprecations();

  // A script's async tasks run to completion before the process exits, so an
  // `async fn main` needs no top-level `await` (PHASE 11.2.2). The helpers are
  // global, so a module may have emitted them for this chunk.
  if (asyncPrelude_ || asyncPreludeEmitted_) {
    compileHelperCall(kAsyncFinish, {}, currentLine_, currentCol_);
  }
  emit(OpCode::HALT);

  bc_.numRegisters = maxReg_;
  bc_.numLocals = maxLocal_;
  return std::move(bc_);
}

void Compiler::compileAsyncPrelude() {
  asyncPrelude_ = true;
  if (asyncPreludeEmitted_) return;
  Parser parser(lex(kAsyncPreludeSource, 1, 1, /*internal=*/true), "<async prelude>");
  StmtPtr program = parser.parseProgram();
  const bool savedModuleBody = moduleBody_;
  const bool savedStrict = strictTypes_;
  moduleBody_ = false;
  // The prelude is scaffolding the compiler injects, not a signature the author
  // wrote, so the strict rule does not apply to it.
  strictTypes_ = false;
  try {
    if (const auto* block = std::get_if<BlockStmt>(&program->node)) {
      compileBlockBody(*block);
    } else {
      compileStmt(*program);
    }
  } catch (...) {
    moduleBody_ = savedModuleBody;
    strictTypes_ = savedStrict;
    throw;
  }
  moduleBody_ = savedModuleBody;
  strictTypes_ = savedStrict;
  asyncPreludeEmitted_ = true;
}

Bytecode Compiler::compileExpression(const ExprPtr& expr) {
  resetChunk("<expression>");
  if (!expr) fail("empty expression", 1, 1);

  // Expressions run in the global scope: a REPL entry can read and write the
  // globals defined by earlier entries. The session state (types, imports) is
  // kept, so an expression sees the definitions of previous entries.
  scopes_.push_back(Scope{});
  int result = compileExpr(*expr);
  emit(OpCode::RETURN, result);
  bc_.numRegisters = maxReg_;
  bc_.numLocals = maxLocal_;
  return std::move(bc_);
}

Bytecode Compiler::compileRepl(const StmtPtr& program) {
  // A definition is committed only when its entry compiles: the session state
  // is snapshotted and restored if the entry throws. Without this, an entry
  // that materializes an import and then fails would leave that import marked
  // as bound although its bytecode never ran, and the next entry would see a
  // module that is not there.
  SessionSnapshot saved = snapshotSession();
  try {
    return compileReplEntry(program);
  } catch (...) {
    restoreSession(std::move(saved));
    throw;
  }
}

Compiler::SessionSnapshot Compiler::snapshotSession() const {
  SessionSnapshot snapshot;
  snapshot.globalConsts = globalConsts_;
  snapshot.userGlobals = userGlobals_;
  snapshot.globalTypes = globalTypes_;
  snapshot.structDefs = structDefs_;
  snapshot.classNames = classNames_;
  snapshot.classDefs = classDefs_;
  snapshot.classMethodDefs = classMethodDefs_;
  snapshot.classAncestors = classAncestors_;
  snapshot.classInterfaces = classInterfaces_;
  snapshot.classInfos = classInfos_;
  snapshot.enumNames = enumNames_;
  snapshot.enumMembers = enumMembers_;
  snapshot.enumMemberOwners = enumMemberOwners_;
  snapshot.functionReturnTypes = functionReturnTypes_;
  snapshot.asyncReturnTypes = asyncReturnTypes_;
  snapshot.functionParams = functionParams_;
  snapshot.functionTypeParams = functionTypeParams_;
  snapshot.structTypeParams = structTypeParams_;
  snapshot.nativeSigs = nativeSigs_;
  snapshot.externSignatures = externSignatures_;
  snapshot.mustUseGlobals = mustUseGlobals_;
  snapshot.deprecatedGlobals = deprecatedGlobals_;
  snapshot.loadedModules = loadedModules_;
  snapshot.materializedModules = materializedModules_;
  snapshot.namespaces = namespaces_;
  snapshot.importedNames = importedNames_;
  snapshot.moduleByBindingPath = moduleByBindingPath_;
  return snapshot;
}

void Compiler::restoreSession(SessionSnapshot snapshot) {
  globalConsts_ = std::move(snapshot.globalConsts);
  userGlobals_ = std::move(snapshot.userGlobals);
  globalTypes_ = std::move(snapshot.globalTypes);
  structDefs_ = std::move(snapshot.structDefs);
  classNames_ = std::move(snapshot.classNames);
  classDefs_ = std::move(snapshot.classDefs);
  classMethodDefs_ = std::move(snapshot.classMethodDefs);
  classAncestors_ = std::move(snapshot.classAncestors);
  classInterfaces_ = std::move(snapshot.classInterfaces);
  classInfos_ = std::move(snapshot.classInfos);
  enumNames_ = std::move(snapshot.enumNames);
  enumMembers_ = std::move(snapshot.enumMembers);
  enumMemberOwners_ = std::move(snapshot.enumMemberOwners);
  functionReturnTypes_ = std::move(snapshot.functionReturnTypes);
  asyncReturnTypes_ = std::move(snapshot.asyncReturnTypes);
  functionParams_ = std::move(snapshot.functionParams);
  functionTypeParams_ = std::move(snapshot.functionTypeParams);
  structTypeParams_ = std::move(snapshot.structTypeParams);
  nativeSigs_ = std::move(snapshot.nativeSigs);
  externSignatures_ = std::move(snapshot.externSignatures);
  mustUseGlobals_ = std::move(snapshot.mustUseGlobals);
  deprecatedGlobals_ = std::move(snapshot.deprecatedGlobals);
  loadedModules_ = std::move(snapshot.loadedModules);
  materializedModules_ = std::move(snapshot.materializedModules);
  namespaces_ = std::move(snapshot.namespaces);
  importedNames_ = std::move(snapshot.importedNames);
  moduleByBindingPath_ = std::move(snapshot.moduleByBindingPath);
}

Bytecode Compiler::compileLoaded(const StmtPtr& program, ImportLoader loader,
                                 const std::string& name) {
  // A loaded file runs in the current session: it sees the session's structs,
  // types and imports, and the definitions it adds stay for later entries,
  // unlike `compile` which starts clean. Only the file's own import loader is
  // swapped in (so its imports resolve relative to the file) and restored
  // afterwards. The session is snapshotted first so a file that fails to
  // compile leaves the session untouched, exactly like a failed REPL entry.
  SessionSnapshot saved = snapshotSession();
  ImportLoader savedLoader = std::move(importLoader_);
  importLoader_ = std::move(loader);
  try {
    resetChunk(name);
    Bytecode result = compileTopLevelBody(program);
    importLoader_ = std::move(savedLoader);
    return result;
  } catch (...) {
    importLoader_ = std::move(savedLoader);
    restoreSession(std::move(saved));
    throw;
  }
}

Bytecode Compiler::compileReplEntry(const StmtPtr& program) {
  resetChunk();
  if (!program) fail("empty program", 1, 1);

  scopes_.push_back(Scope{});
  if (stmtContainsAsync(*program)) compileAsyncPrelude();
  const auto* block = std::get_if<BlockStmt>(&program->node);
  if (!block) {
    compileStmt(*program);
    emit(OpCode::HALT);
  } else {
    // Register struct shapes first, then hoist top-level function declarations.
    registerStructDecls(*block);
    registerClassDecls(*block);
    registerEnumDecls(*block);
    registerImportedEnums(*block);
    registerDeclaredGlobals(*block);
    registerNativeDecls(*block);
    registerMustUseDecls(*block);
    registerImportBindings(*block);
    for (const auto& child : block->stmts) {
      if (!child) continue;
      if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        compileFnDecl(*fn, child->line, child->col);
      } else if (const auto* ext = std::get_if<ExternBlockStmt>(&child->node)) {
        compileExternBlock(*ext, child->line, child->col);
      }
    }
    const size_t count = block->stmts.size();
    for (size_t i = 0; i < count; ++i) {
      const StmtPtr& child = block->stmts[i];
      if (!child || std::holds_alternative<FnDeclStmt>(child->node)) continue;
      if (std::holds_alternative<ExternBlockStmt>(child->node)) continue;
      const bool isLast = i + 1 == count;
      if (isLast) {
        if (const auto* expression = std::get_if<ExprStmt>(&child->node)) {
          int result = compileExpr(*expression->expr);
          emit(OpCode::RETURN, result);
          flushModuleNativeUses();
          bc_.numRegisters = maxReg_;
          bc_.numLocals = maxLocal_;
          return std::move(bc_);
        }
      }
      compileStmt(*child);
    }
    emit(OpCode::HALT);
  }

  flushModuleNativeUses();
  bc_.numRegisters = maxReg_;
  bc_.numLocals = maxLocal_;
  return std::move(bc_);
}

Bytecode compileProgram(const StmtPtr& program) { return Compiler{}.compile(program); }

// ----------------------------------------------------------------- statements

void Compiler::compileBlockBody(const BlockStmt& block) {
  registerBlockMetadata(block);
  hoistBlockFunctions(block);
  compileBlockStatements(block);
}

void Compiler::registerBlockMetadata(const BlockStmt& block) {
  // A `struct` is compile-time metadata, so register the whole block's shapes
  // before compiling anything: a hoisted function that builds a literal must
  // already see them.
  registerStructDecls(block);
  registerClassDecls(block);
  registerEnumDecls(block);
  registerImportedEnums(block);
  registerImportedStructs(block);
  registerNativeDecls(block);
  registerMustUseDecls(block);
  // Register the module binding paths before hoisting, so a hoisted function
  // that reads a module's native export (`std.math.pow`) is recognised. A module
  // body is compiled here, so this is where a module's own qualified imports are
  // recorded (PHASE 7f.2). Imports are top-level only, so a nested block has
  // none and the call is a no-op.
  registerImportBindings(block);
}

void Compiler::hoistBlockFunctions(const BlockStmt& block) {
  // Function declarations are hoisted within their block, so a call can appear
  // before the declaration and mutually recursive local functions can resolve
  // each other. Block-local `let`/`var` declarations also need their slots
  // reserved up front: a hoisted function declared after such a binding must
  // capture its cell (the interpreter resolves free names against the whole
  // block environment).
  bool hasHoistedFunction = false;
  for (const auto& child : block.stmts) {
    if (child && std::holds_alternative<FnDeclStmt>(child->node)) {
      hasHoistedFunction = true;
      break;
    }
  }

  if (!inGlobalScope() && hasHoistedFunction) {
    std::unordered_map<std::string, int> blockSlots;
    std::unordered_map<std::string, TypeRef> blockTypes;
    std::unordered_map<std::string, bool> blockNatives;
    std::unordered_map<std::string, bool> blockMustUse;
    std::unordered_map<std::string, Deprecation> blockDeprecated;
    std::unordered_map<std::string, bool> blockImmutable;
    for (const auto& [name, local] : scopes_.back().vars) {
      blockSlots[name] = local.slot;
      blockImmutable[name] = local.isImmutable;
    }

    int nilReg = -1;
    auto ensureNil = [&]() {
      if (nilReg < 0) {
        nilReg = allocReg();
        emit(OpCode::LOADK, nilReg, addConstant(Value()));
      }
    };

    // Reserve slots in source order. A `var` reuses a binding already present
    // in this scope; `let`/`const` always create a fresh cell. The binding's
    // type (PHASE 6.5) is recorded here too, so a hoisted closure sees the
    // annotated or inferred type of a binding declared later.
    for (const auto& child : block.stmts) {
      if (!child) continue;
      if (const auto* let = std::get_if<LetStmt>(&child->node)) {
        TypeRef type = let->type;
        if (!type.isPresent() && let->init) {
          type = inferExprType(*let->init);
          // A `void` initializer has no value, so the binding stays untyped
          // (mirrors `compileLet`); otherwise a hoisted closure reading it
          // would see a bogus `void` type.
          if (type.name == "void") type = TypeRef{};
        }
        blockTypes[let->name] = type;
        blockImmutable[let->name] = let->kind != Tok::Var;
        auto found = blockSlots.find(let->name);
        if (let->kind == Tok::Var && found != blockSlots.end()) {
          let->predeclaredSlot = found->second;
        } else {
          int slot = allocLocalSlot();
          blockSlots[let->name] = slot;
          let->predeclaredSlot = slot;
          // Create the cell before any closure is built: a hoisted function
          // captures the slot while it is still nil, so the cell must already
          // exist and be the one the later declaration fills in. A suspending
          // async body boxes it (PHASE 11.2.3).
          ensureNil();
          if (boxLocals_) {
            int box = emitBoxNew(nilReg, currentLine_, currentCol_);
            emit(OpCode::DECLLOCAL, box, slot);
            freeReg();
          } else {
            emit(OpCode::DECLLOCAL, nilReg, slot);
          }
        }
      } else if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        blockTypes[fn->name] = TypeRef{"function", false};
        blockNatives[fn->name] = fn->isNative;
        blockMustUse[fn->name] = fn->mustUse;
        blockDeprecated[fn->name] = fn->deprecation;
        auto found = blockSlots.find(fn->name);
        int slot;
        if (found != blockSlots.end()) {
          slot = found->second;
        } else {
          slot = allocLocalSlot();
          blockSlots[fn->name] = slot;
          ensureNil();
          if (boxLocals_) {
            int box = emitBoxNew(nilReg, currentLine_, currentCol_);
            emit(OpCode::DECLLOCAL, box, slot);
            freeReg();
          } else {
            emit(OpCode::DECLLOCAL, nilReg, slot);
          }
        }
        fn->predeclaredSlot = slot;
      }
    }
    if (nilReg >= 0) freeReg();

    // Compile hoisted functions with every block-local name visible, so their
    // bodies capture the right cells even when the declaration appears later.
    std::unordered_map<std::string, LocalVar> beforeHoisting = scopes_.back().vars;
    for (const auto& [name, slot] : blockSlots) {
      LocalVar var{name,
                   slot,
                   blockImmutable[name],
                   blockTypes[name],
                   blockNatives[name],
                   blockMustUse[name]};
      var.deprecation = blockDeprecated[name];
      var.boxed = boxLocals_;
      scopes_.back().vars[name] = var;
    }
    for (const auto& child : block.stmts) {
      if (!child) continue;
      if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        compileFnDecl(*fn, child->line, child->col);
      }
    }

    // Restore source-order visibility for ordinary statements. Only hoisted
    // function names stay visible before their textual declaration.
    scopes_.back().vars = std::move(beforeHoisting);
    for (const auto& child : block.stmts) {
      if (!child) continue;
      if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        int slot = fn->predeclaredSlot;
        LocalVar var{fn->name, slot, false, TypeRef{"function", false}, fn->isNative, fn->mustUse};
        var.deprecation = fn->deprecation;
        var.boxed = boxLocals_;
        scopes_.back().vars[fn->name] = var;
      }
    }
  } else if (hasHoistedFunction) {
    // A block compiled directly in the global scope has no local slots; the
    // declarations still run before the other statements, as in `compile`.
    for (const auto& child : block.stmts) {
      if (!child) continue;
      if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        compileFnDecl(*fn, child->line, child->col);
      }
    }
  }
}

void Compiler::compileBlockStatements(const BlockStmt& block) {
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (std::holds_alternative<FnDeclStmt>(child->node)) continue;
    compileStmt(*child);
  }
}

void Compiler::compileScopedBlock(const Stmt& stmt) {
  const auto* block = std::get_if<BlockStmt>(&stmt.node);
  if (!block) {
    compileStmt(stmt);
    return;
  }
  pushScope();
  compileBlockBody(*block);
  // Normal fall-through leaves the scope, so its deferred blocks run now.
  emitDeferredBlocks(scopes_.size());
  popScope();
}

void Compiler::compileStmt(const Stmt& stmt) {
  DepthGuard guard(*this);
  currentLine_ = stmt.line;
  currentCol_ = stmt.col;
  std::visit(Overloaded{
                 [&](const ExprStmt& s) {
                   checkDiscardedCall(*s.expr);
                   compileExpr(*s.expr);
                   freeReg();
                 },
                 [&](const LetStmt& s) { compileLet(s); },
                 [&](const FnDeclStmt& s) { compileFnDecl(s, stmt.line, stmt.col); },
                 [&](const StructDeclStmt& s) { compileStructDecl(s, stmt.line, stmt.col); },
                 // An enum is compile-time metadata: `registerEnumDecls` recorded its
                 // members before anything in the block was compiled, and every use is
                 // a `LOADK` of the folded integer. The declaration emits nothing.
                 [&](const EnumDeclStmt&) {},
                 // An annotation declaration is compile-time metadata too: the parser
                 // validated every use against it and nothing reaches the bytecode.
                 [&](const AnnotationDeclStmt&) {},
                 [&](const BlockStmt& s) {
                   pushScope();
                   compileBlockBody(s);
                   // A standalone block is a scope: its deferred blocks run on exit.
                   emitDeferredBlocks(scopes_.size());
                   popScope();
                 },
                 [&](const ReturnStmt& s) { compileReturn(s); },
                 [&](const IfStmt& s) { compileIf(s); },
                 [&](const WhileStmt& s) { compileWhile(s); },
                 [&](const DoWhileStmt& s) { compileDoWhile(s); },
                 [&](const ForStmt& s) { compileFor(s); },
                 [&](const ForInStmt& s) { compileForIn(s); },
                 [&](const SwitchStmt& s) { compileSwitch(s); },
                 [&](const MatchStmt& s) { compileMatch(s); },
                 [&](const BreakStmt&) { compileBreak(stmt); },
                 [&](const ContinueStmt&) { compileContinue(stmt); },
                 [&](const DeferStmt& s) { compileDefer(s); },
                 [&](const ImportStmt& s) { compileImport(s, stmt.line, stmt.col); },
                 [&](const ExternBlockStmt& s) { compileExternBlock(s, stmt.line, stmt.col); },
                 [&](const auto&) {
                   fail("this statement is not supported by the bytecode compiler yet (Phase 6)",
                        stmt.line, stmt.col);
                 },
             },
             stmt.node);
}

void Compiler::compileLet(const LetStmt& s) {
  int reg;
  if (s.init) {
    reg = compileExpr(*s.init);
  } else {
    reg = allocReg();
    emit(OpCode::LOADK, reg, addConstant(Value()));
  }

  // Type handling (PHASE 6.5). An explicit annotation wins and is checked
  // against the initializer; without one, the type is inferred from the
  // initializer when it is evident. Types are metadata only, so the emitted
  // code below is the same either way.
  TypeRef declared = s.type;
  if (s.init) {
    TypeRef inferred = inferExprType(*s.init);
    if (declared.isPresent()) {
      checkAssignable(inferred, declared, "'" + s.name + "'", s.init->line, s.init->col);
    } else if (inferred.isPresent() && inferred.name != "nil" && inferred.name != "void") {
      // `let x = nil` stays untyped, so a later `x = 5` is allowed. So does
      // `let x = voidNative();`: a void expression has no value to type.
      declared = inferred;
    }
  } else if (declared.isPresent()) {
    // `var x: int;` binds nil, which only a nullable target accepts.
    checkAssignable(TypeRef{"nil", true}, declared, "'" + s.name + "'", currentLine_,
                    currentCol_);
  }

  if (inGlobalScope()) {
    // Top level: global variable (persists in the REPL). The write mode
    // records the binding's immutability so the VM enforces it at run time.
    emitDeclareGlobal(reg, s.name, s.kind != Tok::Var);
    declareGlobal(s.name, s.kind != Tok::Var);
    declareGlobalType(s.name, declared);
    userGlobals_.insert(s.name);
    // A global binding replaces a `native fn` of the same name, so its
    // signature no longer applies to calls of the name. The same goes for a
    // user function's declared return type.
    nativeSigs_.erase(s.name);
    functionReturnTypes_.erase(s.name);
    functionParams_.erase(s.name);
    functionTypeParams_.erase(s.name);
    // The binding is no longer the `@MustUse`/`@Deprecated` function it may
    // have shadowed.
    mustUseGlobals_.erase(s.name);
    deprecatedGlobals_.erase(s.name);
  } else {
    // `compileBlockBody` reserved a slot (and created its cell) for every
    // direct declaration of the block. Fill that cell instead of allocating a
    // second one, so hoisted closures keep sharing it.
    if (s.predeclaredSlot >= 0) {
      int slot = s.predeclaredSlot;
      if (boxLocals_) {
        emitBoxedLocalWrite(slot, reg, currentLine_, currentCol_);
      } else {
        emit(OpCode::SETLOCAL, reg, slot);
      }
      LocalVar var{s.name, slot, s.kind != Tok::Var, declared};
      var.boxed = boxLocals_;
      scopes_.back().vars[s.name] = var;
    } else if (s.kind == Tok::Var) {
      // `var` redeclares a binding only when it already exists in the *current*
      // scope. A declaration in a nested block shadows an enclosing binding by
      // creating a new cell.
      auto existing = scopes_.back().vars.find(s.name);
      if (existing != scopes_.back().vars.end()) {
        if (existing->second.boxed) {
          emitBoxedLocalWrite(existing->second.slot, reg, currentLine_, currentCol_);
        } else {
          emit(OpCode::SETLOCAL, reg, existing->second.slot);
        }
        existing->second.type = declared;
      } else {
        int slot = declareLocal(s.name, false, declared);
        if (boxLocals_) {
          int box = emitBoxNew(reg, currentLine_, currentCol_);
          emit(OpCode::DECLLOCAL, box, slot);
          freeReg();
        } else {
          emit(OpCode::DECLLOCAL, reg, slot);
        }
      }
    } else {
      // Nested block: frame-local variable. The declaration happens after the
      // initializer is compiled.
      int slot = declareLocal(s.name, s.kind != Tok::Var, declared);
      if (boxLocals_) {
        int box = emitBoxNew(reg, currentLine_, currentCol_);
        emit(OpCode::DECLLOCAL, box, slot);
        freeReg();
      } else {
        emit(OpCode::DECLLOCAL, reg, slot);
      }
    }
  }
  freeReg();
}

// ------------------------------------------------------------------- modules

ImportedModule Compiler::importModule(const StmtPtr& program, const std::string& path) {
  // A module is compiled like a function body: its top-level bindings become
  // locals of the module's own frame (never globals), so a module's internals
  // cannot leak into the importing program. The proto returns a table of the
  // module's public names. `moduleBody_` tells `compileLet`/`compileFnDecl`
  // that a declaration at scope depth 0 is still a local.
  //
  // The module is compiled in a fresh chunk: the compiler state of the chunk
  // that requested the import (its registers, scopes and loops) is saved and
  // restored around the module, exactly as `compileFunctionProto` does for a
  // function. A module that imports another module nests these save/restores.
  Bytecode savedChunk = std::move(bc_);
  // A module body is its own frame: the narrowing of the importing chunk does
  // not apply to it.
  NarrowingState savedNarrowing = std::move(narrowing_);
  narrowing_ = NarrowingState{};
  auto savedUpvalueNames = std::move(currentUpvalueNames_);
  const int savedNextReg = nextReg_;
  const int savedMaxReg = maxReg_;
  const int savedNextLocal = nextLocal_;
  const int savedMaxLocal = maxLocal_;
  std::vector<Scope> savedScopes = std::move(scopes_);
  std::vector<Loop> savedLoops = std::move(loops_);
  const int savedLine = currentLine_;
  const int savedCol = currentCol_;
  const bool savedInFunction = inFunction_;
  const bool savedModuleBody = moduleBody_;
  auto savedGlobalConsts = std::move(globalConsts_);
  auto savedUserGlobals = std::move(userGlobals_);
  auto savedGlobalTypes = std::move(globalTypes_);
  auto savedStructDefs = std::move(structDefs_);
  auto savedClassNames = std::move(classNames_);
  auto savedClassDefs = std::move(classDefs_);
  auto savedClassMethodDefs = std::move(classMethodDefs_);
  auto savedClassAncestors = std::move(classAncestors_);
  auto savedClassInterfaces = std::move(classInterfaces_);
  auto savedClassInfos = std::move(classInfos_);
  auto savedFunctionReturnTypes = std::move(functionReturnTypes_);
  auto savedAsyncReturnTypes = std::move(asyncReturnTypes_);
  auto savedFunctionParams = std::move(functionParams_);
  auto savedNativeSigs = std::move(nativeSigs_);
  auto savedMustUseGlobals = std::move(mustUseGlobals_);
  auto savedDeprecatedGlobals = std::move(deprecatedGlobals_);
  auto savedDeprecatedBodies = std::move(deprecatedBodies_);
  std::deque<FuncState> savedFuncStack = std::move(funcStack_);
  // A module's imports are its own: the namespace tables, bound names and
  // wildcard bindings it creates must not be visible to the importing program
  // (nor to a sibling module), so they are saved and restored around the body.
  // `modulePath_`/`moduleImportNames_` give the module-local global names its
  // imports bind to (see `importBindingName`).
  auto savedNamespaces = std::move(namespaces_);
  auto savedImportedNames = std::move(importedNames_);
  auto savedModuleByBindingPath = std::move(moduleByBindingPath_);
  auto savedPendingModuleUses = std::move(pendingModuleUses_);
  auto savedPendingGlobalReads = std::move(pendingGlobalReads_);
  auto savedEnumNames = std::move(enumNames_);
  auto savedEnumMembers = std::move(enumMembers_);
  auto savedEnumMemberOwners = std::move(enumMemberOwners_);
  auto savedDeclaredGlobals = std::move(declaredGlobals_);
  std::string savedModulePath = std::move(modulePath_);
  auto savedModuleImportNames = std::move(moduleImportNames_);

  bc_ = Bytecode{};
  bc_.name = path;
  currentUpvalueNames_.clear();
  nextReg_ = 0;
  maxReg_ = 0;
  nextLocal_ = 0;
  maxLocal_ = 0;
  scopes_.clear();
  loops_.clear();
  funcStack_.clear();
  inFunction_ = false;
  moduleBody_ = true;
  modulePath_ = path;
  moduleImportNames_.clear();
  globalConsts_.clear();
  userGlobals_.clear();
  globalTypes_.clear();
  structDefs_.clear();
  nativeSigs_.clear();
  functionReturnTypes_.clear();
  asyncReturnTypes_.clear();
  functionParams_.clear();
  mustUseGlobals_.clear();
  deprecatedGlobals_.clear();
  deprecatedBodies_.clear();
  pendingGlobalReads_.clear();
  namespaces_.clear();
  importedNames_.clear();
  enumNames_.clear();
  enumMembers_.clear();
  enumMemberOwners_.clear();
  declaredGlobals_.clear();

  std::vector<std::string> symbols;
  const auto* block = program ? std::get_if<BlockStmt>(&program->node) : nullptr;
  if (block) {
    // Public names, in declaration order: every top-level binding whose name
    // does not start with '_' (the private marker).
    for (const auto& child : block->stmts) {
      if (!child) continue;
      const std::string* name = nullptr;
      bool isPublic = false;
      if (const auto* let = std::get_if<LetStmt>(&child->node)) {
        name = &let->name;
        isPublic = let->isPublic;
      } else if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        name = &fn->name;
        isPublic = fn->isPublic;
      }
      // A leading '_' is the private marker; `@Public` is the one way to export
      // such a name.
      if (name != nullptr && !name->empty() && ((*name)[0] != '_' || isPublic)) {
        symbols.push_back(*name);
      }
    }
  }

  // Record every name the module's own imports will introduce before the body
  // is compiled, so a hoisted function that references an imported name
  // resolves it to the module-local hidden global (see `importBindingName`).
  if (block) predeclareModuleImports(*block);

  compileModuleBody(program);
  moduleBody_ = false;

  // Resolve the module's own qualified accesses to native exports now that its
  // imports are loaded, so a module that reads `std.math.pow` internally records
  // the use on its proto (PHASE 7f.2), and report the module's own uses of a
  // deprecated import.
  flushModuleNativeUses();
  flushDeferredDeprecations();

  ImportedModule module;
  module.path = path;
  module.code = std::make_shared<Bytecode>(std::move(bc_));
  module.symbols = std::move(symbols);
  // Propagate the signature of every public native export, so a qualified call
  // to one (`std.math.pow(2.0)`) is checked at compile time against the module's
  // declaration (PHASE 7f.2). `nativeFns`/`externs` are the module proto's own
  // declarations; only the public ones matter, and `symbols` already excludes
  // the private names (a leading `_`).
  for (const std::string& name : module.symbols) {
    auto sig = nativeSigs_.find(name);
    if (sig != nativeSigs_.end()) module.nativeSigs.emplace(name, sig->second);
  }
  // A public name declared `@Deprecated` travels with the module, so the
  // importing program warns at the use site (`m.old()`, or a wildcard/selective
  // import) without re-parsing the module. The module's declarations are locals
  // of its frame, not globals, so the flag is read from the AST that was just
  // compiled instead of from `deprecatedGlobals_`.
  if (block) {
    for (const auto& child : block->stmts) {
      if (!child) continue;
      const auto* decl = std::get_if<FnDeclStmt>(&child->node);
      if (!decl || !decl->deprecation.present) continue;
      if (decl->name.empty() || (decl->name[0] == '_' && !decl->isPublic)) continue;
      module.deprecated[decl->name] = decl->deprecation;
    }
  }
  // Enums are compile-time metadata, so they are not in `symbols`; carry the
  // module's own declarations beside it for the importer that names the enum
  // (PHASE 6.9 across modules). Only declarations written in this module are
  // exported: an enum the module imported stays private to it.
  if (block) {
    for (const auto& child : block->stmts) {
      if (!child) continue;
      const auto* decl = std::get_if<EnumDeclStmt>(&child->node);
      if (!decl) continue;
      auto found = enumMembers_.find(decl->name);
      if (found != enumMembers_.end()) module.enums[decl->name] = found->second;
    }
  }

  bc_ = std::move(savedChunk);
  currentUpvalueNames_ = std::move(savedUpvalueNames);
  nextReg_ = savedNextReg;
  maxReg_ = savedMaxReg;
  nextLocal_ = savedNextLocal;
  maxLocal_ = savedMaxLocal;
  scopes_ = std::move(savedScopes);
  loops_ = std::move(savedLoops);
  currentLine_ = savedLine;
  currentCol_ = savedCol;
  inFunction_ = savedInFunction;
  moduleBody_ = savedModuleBody;
  globalConsts_ = std::move(savedGlobalConsts);
  userGlobals_ = std::move(savedUserGlobals);
  globalTypes_ = std::move(savedGlobalTypes);
  structDefs_ = std::move(savedStructDefs);
  classNames_ = std::move(savedClassNames);
  classDefs_ = std::move(savedClassDefs);
  classMethodDefs_ = std::move(savedClassMethodDefs);
  classAncestors_ = std::move(savedClassAncestors);
  classInterfaces_ = std::move(savedClassInterfaces);
  classInfos_ = std::move(savedClassInfos);
  functionReturnTypes_ = std::move(savedFunctionReturnTypes);
  asyncReturnTypes_ = std::move(savedAsyncReturnTypes);
  functionParams_ = std::move(savedFunctionParams);
  nativeSigs_ = std::move(savedNativeSigs);
  mustUseGlobals_ = std::move(savedMustUseGlobals);
  deprecatedGlobals_ = std::move(savedDeprecatedGlobals);
  deprecatedBodies_ = std::move(savedDeprecatedBodies);
  funcStack_ = std::move(savedFuncStack);
  namespaces_ = std::move(savedNamespaces);
  importedNames_ = std::move(savedImportedNames);
  moduleByBindingPath_ = std::move(savedModuleByBindingPath);
  pendingModuleUses_ = std::move(savedPendingModuleUses);
  pendingGlobalReads_ = std::move(savedPendingGlobalReads);
  enumNames_ = std::move(savedEnumNames);
  enumMembers_ = std::move(savedEnumMembers);
  enumMemberOwners_ = std::move(savedEnumMemberOwners);
  declaredGlobals_ = std::move(savedDeclaredGlobals);
  modulePath_ = std::move(savedModulePath);
  moduleImportNames_ = std::move(savedModuleImportNames);
  narrowing_ = std::move(savedNarrowing);
  return module;
}

// Compiles a module's top-level statements into `bc_` and returns its public
// surface as a table. Bindings stay frame-local; only names that do not start
// with '_' are exported.
void Compiler::compileModuleBody(const StmtPtr& program) {
  pushScope();
  if (program && stmtContainsAsync(*program)) compileAsyncPrelude();

  if (const auto* block = program ? std::get_if<BlockStmt>(&program->node) : nullptr) {
    // Top-level names of the module shadow a bare enum member, exactly as they
    // do in the root chunk. `importModule` cleared the state for this body, so
    // this sees only the module's own declarations.
    registerDeclaredGlobals(*block);
    // `compileBlockBody` hoists function declarations and pre-declares block
    // locals, exactly as it does for any other block, so a module function can
    // reference a binding declared later in the file.
    compileBlockBody(*block);
  } else if (program) {
    compileStmt(*program);
  }

  // Return the module's public surface as a table: { name = value, ... }.
  // Every top-level declaration lives in the scope pushed above; one that
  // starts with '_' stays private and is simply left out of the table, unless
  // it carries `@Public`.
  std::unordered_set<std::string> publicNames;
  if (const auto* block = program ? std::get_if<BlockStmt>(&program->node) : nullptr) {
    for (const auto& child : block->stmts) {
      if (!child) continue;
      if (const auto* let = std::get_if<LetStmt>(&child->node)) {
        if (let->isPublic) publicNames.insert(let->name);
      } else if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        if (fn->isPublic) publicNames.insert(fn->name);
      }
    }
  }
  int table = allocReg();
  emit(OpCode::NEWTABLE, table, 0, 1);
  for (const auto& entry : scopes_.back().vars) {
    const std::string& name = entry.first;
    if (name.empty() || (name[0] == '_' && publicNames.count(name) == 0)) continue;
    int value = allocReg();
    emit(OpCode::GETLOCAL, value, entry.second.slot);
    emit(OpCode::SETTABLE, value, table, -addString(name) - 1);
    freeReg();
  }
  emit(OpCode::RETURN, table);

  popScope();
  bc_.numRegisters = maxReg_;
  bc_.numLocals = maxLocal_;
}

const ImportedModule& Compiler::loadModule(const std::string& path, int line, int col) {
  auto cached = loadedModules_.find(path);
  if (cached != loadedModules_.end()) return cached->second;

  // A path already being loaded is a cycle (`a -> b -> a`). Report it instead
  // of recursing forever: without this guard the loader would keep re-entering
  // itself until the stack overflows. The message lists the chain so the cycle
  // is visible at a glance.
  if (std::find(loadingStack_.begin(), loadingStack_.end(), path) != loadingStack_.end()) {
    std::string chain;
    bool started = false;
    for (const std::string& active : loadingStack_) {
      if (!started && active != path) continue;
      started = true;
      chain += active;
      chain += " -> ";
    }
    chain += path;
    fail("cyclic import detected: " + chain, line, col);
  }

  if (!importLoader_) {
    fail("module '" + path + "' not found", line, col);
  }
  ImportedSource imported = importLoader_(path, line, col);
  loadingStack_.push_back(path);
  ImportedModule module;
  {
    // Pop the path on scope exit, including when compiling the module body
    // throws, so a failed import cannot leave the stack dirty for the next
    // compile (the REPL reuses one Compiler across entries).
    struct PopGuard {
      std::vector<std::string>& stack;
      ~PopGuard() { stack.pop_back(); }
    } guard{loadingStack_};
    // The module's own strictness, restored on the way out: `std` is migrated
    // file by file, so a strict program still imports a module that opted out,
    // and a loose program still imports a module that is already strict.
    struct StrictGuard {
      bool& flag;
      bool saved;
      ~StrictGuard() { flag = saved; }
    } strictGuard{strictTypes_, strictTypes_};
    if (imported.looseTypes) strictTypes_ = false;
    module = importModule(imported.program, path);
  }
  // A PascalCase last segment marks a class module: one file, one public class,
  // imported by its own name. The rule is opt-in through the file name, so
  // every existing lowercase module keeps the namespace semantics.
  const std::size_t lastDot = path.rfind('.');
  const std::string lastSegment = lastDot == std::string::npos ? path : path.substr(lastDot + 1);
  if (!lastSegment.empty() && lastSegment[0] >= 'A' && lastSegment[0] <= 'Z') {
    // Generated class builders are public so an importing child can reach a
    // parent's field and method tables; they are not part of the module's
    // user-facing surface, so they do not count for the one-class rule.
    std::vector<std::string> exports;
    for (const std::string& symbol : module.symbols) {
      if (symbol.rfind("$class$", 0) != 0) exports.push_back(symbol);
    }
    if (exports.size() != 1 || exports[0] != lastSegment) {
      fail("class module '" + path + "' must export exactly one public name '" + lastSegment +
               "'",
           line, col);
    }
    module.classModule = true;
    module.className = lastSegment;
    // A class module's binding path is a value, not a namespace, so drop the
    // predeclared module mapping: `StringReader.member` must not be resolved as
    // a module export access.
    auto dropMapping = [&](const std::string& key) {
      auto it = moduleByBindingPath_.find(key);
      if (it != moduleByBindingPath_.end() && it->second == path) moduleByBindingPath_.erase(it);
    };
    dropMapping(path);
    dropMapping(lastSegment);
  }
  auto inserted = loadedModules_.emplace(path, std::move(module));
  return inserted.first->second;
}

void Compiler::compileImport(const ImportStmt& import, int line, int col) {
  const ImportedModule& module = loadModule(import.module, line, col);

  if (import.mode == ImportStmt::Mode::Qualified) {
    std::string boundName = import.alias.empty() ? import.module : import.alias;
    if (module.classModule) {
      compileClassImport(module, boundName, line, col);
    } else {
      compileQualifiedImport(module, boundName, line, col);
    }
    // `import a.b;` also binds `b` when that name is free, so the module is
    // reachable without repeating the whole path. An explicit alias already
    // chose the short name, and a single-segment path is its own short name.
    if (import.alias.empty()) {
      const std::size_t dot = import.module.rfind('.');
      if (dot != std::string::npos) {
        std::string shortName = import.module.substr(dot + 1);
        if (shortName != import.module.substr(0, import.module.find('.'))) {
          if (module.classModule) {
            compileClassImport(module, shortName, line, col, true);
          } else {
            compileQualifiedImport(module, shortName, line, col, true);
          }
        }
      }
    }
    return;
  }

  std::vector<std::string> names;
  if (import.mode == ImportStmt::Mode::Wildcard) {
    names = module.symbols;
  } else {
    names = import.names;
    // An interface is a compile-time export too, but it has no table entry:
    // the parser already made its name visible and the compiler must not emit
    // a binding for it.
    std::unordered_set<std::string> interfaces;
    if (interfaceScanner_) {
      for (const auto& entry : interfaceScanner_(import.module)) {
        interfaces.insert(entry.first);
      }
    }
    // An annotation is a compile-time export too: the parser already made its
    // name visible, and importing it binds nothing.
    std::unordered_set<std::string> annotations;
    if (annotationScanner_) {
      for (const auto& entry : annotationScanner_(import.module)) {
        annotations.insert(entry.first);
      }
    }
    // A struct is a compile-time export as well: the parser made its name a type
    // and `registerImportedStructs` gave it its shape, so importing it binds
    // nothing. Only the public names count, as everywhere else.
    std::unordered_set<std::string> structs;
    if (structScanner_) {
      for (const auto& entry : structScanner_(import.module)) {
        if (!entry.first.empty() && entry.first[0] != '_') structs.insert(entry.first);
      }
    }
    for (const std::string& name : names) {
      const bool isValue = std::find(module.symbols.begin(), module.symbols.end(), name) !=
                           module.symbols.end();
      if (!isValue && module.enums.find(name) == module.enums.end() &&
          interfaces.find(name) == interfaces.end() &&
          annotations.find(name) == annotations.end() && structs.find(name) == structs.end()) {
        fail("module '" + import.module + "' has no export named '" + name + "'", line, col);
      }
    }
    names.erase(std::remove_if(names.begin(), names.end(),
                               [&](const std::string& name) {
                                 return interfaces.find(name) != interfaces.end() ||
                                        annotations.find(name) != annotations.end() ||
                                        structs.find(name) != structs.end();
                               }),
                names.end());
  }
  compileNameImport(module, names, line, col);
}

void Compiler::materializeModule(const ImportedModule& module, int line, int col) {
  (void)line;
  (void)col;
  if (materializedModules_.find(module.path) != materializedModules_.end()) return;
  materializedModules_.insert(module.path);

  // A hidden global name contains `$`, which the lexer never accepts in an
  // identifier, so user code cannot collide with it. The hidden global keeps
  // the module's exported table alive for the whole program and, because the
  // `materializedModules_` guard fires first, the body runs at most once even
  // when several imports name the same module.
  int child = static_cast<int>(bc_.children.size());
  bc_.children.push_back(module.code);
  int reg = allocReg();
  emit(OpCode::CLOSURE, reg, child);
  emit(OpCode::CALL, reg, 0);
  emitDeclareGlobal(reg, "$module$" + module.path, false);
  freeReg();
}

std::string Compiler::importBindingName(const std::string& visible) const {
  // Outside a module body (or for a name the module did not import) the binding
  // is the program global, so the visible name is used unchanged.
  if (modulePath_.empty() || moduleImportNames_.find(visible) == moduleImportNames_.end()) {
    return visible;
  }
  // Inside a module, its own imports bind to hidden per-module globals. The `$`
  // is never accepted in an identifier, so the name cannot collide with user
  // code, and two modules importing the same name get distinct bindings.
  return "$imp$" + modulePath_ + "$" + visible;
}

void Compiler::predeclareModuleImports(const BlockStmt& block) {
  // Record every name the module's imports will introduce, before the body is
  // compiled, so a hoisted function that references an imported name binds to
  // the module-local global instead of the program global. Loading a wildcard
  // module here is what lets its exported names be known up front; the load is
  // cached, so `compileImport` reuses it.
  const std::unordered_set<std::string> declaredHere = topLevelDeclaredNames(block);
  for (const auto& child : block.stmts) {
    if (!child) continue;
    const auto* import = std::get_if<ImportStmt>(&child->node);
    if (!import) continue;
    if (import->mode == ImportStmt::Mode::Qualified) {
      const std::string& bound = import->alias.empty() ? import->module : import->alias;
      const std::string root = bound.substr(0, bound.find('.'));
      // Only the root of the namespace is a global; deeper segments are members
      // of it, so a read of `a.b.c` starts by reading the module-local `a`.
      if (declaredHere.find(root) == declaredHere.end()) moduleImportNames_.insert(root);
      // The implicit short name (`math` in `import std.math;`) is a second
      // global the qualified import creates, so a hoisted function may read it
      // before the import statement is compiled.
      if (import->alias.empty()) {
        const std::size_t dot = import->module.rfind('.');
        if (dot == std::string::npos) {
          // A single-segment class module binds the class under its own name.
          moduleImportNames_.insert("$class$fields$" + root);
          moduleImportNames_.insert("$class$methods$" + root);
        } else {
          std::string shortName = import->module.substr(dot + 1);
          if (shortName != root && declaredHere.find(shortName) == declaredHere.end()) {
            moduleImportNames_.insert(shortName);
            // A class module binds the class itself under its short name; a
            // child's hoisted builder calls the parent's generated builders
            // directly.
            moduleImportNames_.insert("$class$fields$" + shortName);
            moduleImportNames_.insert("$class$methods$" + shortName);
          }
        }
      } else {
        moduleImportNames_.insert("$class$fields$" + import->alias);
        moduleImportNames_.insert("$class$methods$" + import->alias);
      }
    } else if (import->mode == ImportStmt::Mode::Wildcard) {
      const ImportedModule& module = loadModule(import->module, child->line, child->col);
      for (const std::string& name : module.symbols) moduleImportNames_.insert(name);
    } else {
      for (const std::string& name : import->names) {
        moduleImportNames_.insert(name);
        // A selected class's generated builders are called from a hoisted
        // constructor, so they must resolve as module-local globals too.
        moduleImportNames_.insert("$class$fields$" + name);
        moduleImportNames_.insert("$class$methods$" + name);
      }
    }
  }
}

void Compiler::registerImportBindings(const BlockStmt& block) {
  // Runs before the block's functions are hoisted: a hoisted function compiled
  // first must already know which visible binding paths name a module, so a
  // qualified read of a module's native export (`std.math.pow`) resolves its
  // binding path even though the `import` statement is compiled later. Only the
  // qualified (dotted) and alias forms name a module table; a wildcard/selective
  // import binds its names to globals, which `compileVariable` records directly.
  //
  // A name the block declares itself (`let`/`var`/`fn`) wins over an import
  // (recordImportBinding), so a chain rooted at such a name is not a module
  // access. `userGlobals_` is not filled yet at this point, so collect the
  // block's own top-level names here.
  //
  // The module is deliberately *not* loaded here: loading it now would compile
  // its body out of source order and disturb the order in which module bodies
  // are materialized (a module must run when its `import` statement is reached).
  // `flushModuleNativeUses` resolves the recorded accesses after the whole chunk
  // is compiled, when every import has been loaded.
  const std::unordered_set<std::string> declaredHere = topLevelDeclaredNames(block);
  std::vector<std::pair<std::string, std::string>> shortNames;
  for (const auto& child : block.stmts) {
    if (!child) continue;
    const auto* import = std::get_if<ImportStmt>(&child->node);
    if (!import || import->mode != ImportStmt::Mode::Qualified) continue;
    const std::string& bindingPath = import->alias.empty() ? import->module : import->alias;
    const std::string shadowRoot = bindingPath.substr(0, bindingPath.find('.'));
    if (declaredHere.find(shadowRoot) == declaredHere.end()) {
      moduleByBindingPath_[bindingPath] = import->module;
    }
    // The short name is a separate binding path (`math` in `import std.math;`),
    // so a declared root does not suppress it.
    if (import->alias.empty()) {
      const std::size_t dot = import->module.rfind('.');
      if (dot != std::string::npos) {
        std::string shortName = import->module.substr(dot + 1);
        if (shortName != shadowRoot && declaredHere.find(shortName) == declaredHere.end()) {
          shortNames.emplace_back(std::move(shortName), import->module);
        }
      }
    }
  }
  // Add the convenience names only after every explicit binding path is in the
  // map, so a short name can never overwrite an alias (`import a.util;` after
  // `import b.util as util;` must keep `util` on `b.util`).
  for (const auto& [shortName, module] : shortNames) {
    moduleByBindingPath_.emplace(shortName, module);
  }
}

int Compiler::ensureNamespace(const std::string& prefix, int line, int col) {
  (void)line;
  (void)col;
  std::vector<std::string> segments = splitDotted(prefix);

  // Walk the path from the root, materializing every missing segment as a
  // table member of its parent. Only the root is a global: a nested namespace
  // such as `a.b` lives inside `a`, so re-visiting it must read it through the
  // parent (`GETTABLE`), never with `GETGLOBAL` (there is no `a.b` global).
  // `current` always holds the table for the deepest segment, so the walk can
  // continue and the caller receives the innermost namespace to attach the
  // module to. Registers for outer segments are left allocated; the caller
  // frees the whole span when it is done.
  int current = -1;
  std::string path;
  for (const std::string& segment : segments) {
    path = path.empty() ? segment : path + "." + segment;
    const bool exists = namespaces_.find(path) != namespaces_.end();
    int next = allocReg();
    if (!exists) {
      emit(OpCode::NEWTABLE, next, 0, 1);
      if (current < 0) {
        // Root: the namespace table is a global (module-local inside a module,
        // so a module's own namespace never reaches the importing program).
        emitDeclareGlobal(next, importBindingName(path), false);
        declareGlobal(path, false);
      } else {
        // Intermediate: attach the new table to its parent.
        emit(OpCode::SETTABLE, next, current, -addString(segment) - 1);
      }
      namespaces_.insert(path);
    } else if (current < 0) {
      emit(OpCode::GETGLOBAL, next, addString(importBindingName(path)));
    } else {
      emit(OpCode::GETTABLE, next, current, -addString(segment) - 1);
    }
    current = next;
  }
  return current;
}

void Compiler::compileQualifiedImport(const ImportedModule& module, const std::string& boundName,
                                      int line, int col, bool implicitShortAlias) {
  std::vector<std::string> segments = splitDotted(boundName);
  // The module body runs on import even when the binding below is skipped, so
  // its side effects match the wildcard form.
  materializeModule(module, line, col);

  // A dotted path binds its *root* namespace ("m" in "m.a"): that is the only
  // name that can collide with an alias or a wildcard name, and sibling
  // modules under the same root share the table. An alias binds its own name.
  const bool isAlias = segments.size() == 1;
  const std::string& visible = isAlias ? boundName : segments.front();
  const ImportBinding::Kind kind =
      isAlias ? ImportBinding::Kind::Module : ImportBinding::Kind::Namespace;
  // A local binding wins, a repeated import is a no-op, and a genuine
  // collision with another import form is a compile error (docs/language.md §18.3).
  if (!recordImportBinding(visible, kind, module.path, line, col, implicitShortAlias))
    return;

  int table = allocReg();
  emit(OpCode::GETGLOBAL, table, addString("$module$" + module.path));

  // Bind the module table at the visible name. A dotted path becomes a real
  // namespace tree of maps (`std.math.sqrt` is the ordinary member chain); a
  // bare alias binds the table directly.
  if (isAlias) {
    emitDeclareGlobal(table, importBindingName(boundName), false);
    declareGlobal(boundName, false);
  } else {
    if (namespaces_.find(boundName) != namespaces_.end()) {
      // A parent module imported after one of its children must not replace the
      // namespace table: merge its public names into the existing table, so the
      // child paths survive whichever import comes first (`std.io` and
      // `std.io.text`, in either order).
      int leaf = ensureNamespace(boundName, line, col);
      for (const std::string& symbol : module.symbols) {
        int member = allocReg();
        emit(OpCode::GETTABLE, member, table, -addString(symbol) - 1);
        emit(OpCode::SETTABLE, member, leaf, -addString(symbol) - 1);
      }
    } else {
      int parent = ensureNamespace(boundName.substr(0, boundName.rfind('.')), line, col);
      emit(OpCode::SETTABLE, table, parent, -addString(segments.back()) - 1);
    }
    // The leaf is a table too. Recording it lets a later child import read the
    // parent instead of replacing it with a fresh namespace.
    namespaces_.insert(boundName);
    freeReg();
  }
  freeReg(nextReg_ - table);
}

void Compiler::compileClassImport(const ImportedModule& module, const std::string& boundName,
                                  int line, int col, bool implicitShortAlias) {
  std::vector<std::string> segments = splitDotted(boundName);
  // The module body runs on import even when the binding below is skipped, so
  // its side effects match the wildcard form.
  materializeModule(module, line, col);

  // A class module's binding is a value, not a table: drop any predeclared
  // module mapping so a member access on the class is not resolved as a module
  // export access.
  auto mapping = moduleByBindingPath_.find(boundName);
  if (mapping != moduleByBindingPath_.end() && mapping->second == module.path) {
    moduleByBindingPath_.erase(mapping);
  }

  const bool isAlias = segments.size() == 1;
  const std::string& visible = isAlias ? boundName : segments.front();
  const ImportBinding::Kind kind =
      isAlias ? ImportBinding::Kind::Name : ImportBinding::Kind::Namespace;
  if (!recordImportBinding(visible, kind, module.path, line, col, implicitShortAlias)) return;

  int table = allocReg();
  emit(OpCode::GETGLOBAL, table, addString("$module$" + module.path));
  int value = allocReg();
  emit(OpCode::GETTABLE, value, table, -addString(module.className) - 1);

  if (isAlias) {
    emitDeclareGlobal(value, importBindingName(boundName), false);
    declareGlobal(boundName, false);
  } else {
    int parent = ensureNamespace(boundName.substr(0, boundName.rfind('.')), line, col);
    emit(OpCode::SETTABLE, value, parent, -addString(segments.back()) - 1);
  }
  freeReg(nextReg_ - table);

  // A class module is a value, not a namespace: only its single-name binding
  // (short name or alias) can reach it. Bind the parent's generated builders
  // under that same name so a child's constructor can call them directly.
  if (!isAlias) return;
  for (const char* kind : {"fields", "methods"}) {
    const std::string helper = std::string("$class$") + kind + "$" + module.className;
    const std::string visibleHelper = std::string("$class$") + kind + "$" + boundName;
    int helperTable = allocReg();
    emit(OpCode::GETGLOBAL, helperTable, addString("$module$" + module.path));
    int helperValue = allocReg();
    emit(OpCode::GETTABLE, helperValue, helperTable, -addString(helper) - 1);
    emitDeclareGlobal(helperValue, importBindingName(visibleHelper), false);
    declareGlobal(visibleHelper, false);
    freeReg(nextReg_ - helperTable);
  }
}

bool Compiler::recordImportBinding(const std::string& visible, ImportBinding::Kind kind,
                                   const std::string& module, int line, int col,
                                   bool implicitShortAlias) {
  // A name the importing module declares itself (`let`/`var`/`fn`) always wins
  // over an import, whatever the order of the declarations. Such a name is not
  // an import binding, so it never triggers an ambiguity either (DEVELOPMENT.md
  // §18.3).
  if (userGlobals_.find(visible) != userGlobals_.end()) {
    // The declaration owns the name; the convenience short binding is gone, so
    // a member chain rooted at it must not be resolved as a module export.
    if (implicitShortAlias) {
      auto it = moduleByBindingPath_.find(visible);
      if (it != moduleByBindingPath_.end() && it->second == module) {
        moduleByBindingPath_.erase(it);
      }
    }
    return false;
  }

  // A declared `struct` is compile-time metadata, not a value binding, so
  // `userGlobals_` does not track it. An import must not silently take the name
  // either: `Name { ... }` would stay a struct literal (that form wins), hiding
  // the import and leaving `Name.member` to fail with "undefined variable". The
  // winner would be undefined, so report the collision. `registerStructDecls`
  // records every struct of the block before any statement compiles, so this
  // catches both source orders (docs/language.md §18.3).
  if (structDefs_.find(visible) != structDefs_.end()) {
    // The short name is a convenience, not the import itself: a struct that
    // owns the name only suppresses it, while `std.internal.sdl` keeps working.
    if (implicitShortAlias) {
      auto it = moduleByBindingPath_.find(visible);
      if (it != moduleByBindingPath_.end() && it->second == module) {
        moduleByBindingPath_.erase(it);
      }
      return false;
    }
    fail("'" + visible + "' is ambiguous between struct '" + visible + "' and module '" +
             module + "'; rename one of them to disambiguate",
         line, col);
  }
  // An enum name is a namespace for its members (`Color.RED`), so an import
  // must not bind it either: the qualified form would become ambiguous.
  if (enumNames_.find(visible) != enumNames_.end()) {
    fail("'" + visible + "' is ambiguous between enum '" + visible + "' and module '" +
             module + "'; rename one of them to disambiguate",
         line, col);
  }

  auto existing = importedNames_.find(visible);
  if (existing == importedNames_.end()) {
    importedNames_[visible] = ImportBinding{kind, module, implicitShortAlias};
    return true;
  }
  ImportBinding& previous = existing->second;
  // Importing the very same binding again is not a conflict. An explicit use
  // upgrades an earlier convenience binding.
  if (previous.kind == kind && previous.module == module) {
    if (!implicitShortAlias) previous.implicit = false;
    return false;
  }
  // The convenience short name is weaker than an explicit import: an explicit
  // binding of the same name replaces it, and an explicit binding already owns
  // the name. This is what lets `import std.datetime;` coexist with a wildcard
  // that exports a member also called `datetime`.
  if (previous.implicit && !implicitShortAlias) {
    // A non-module binding is not a table, so the short name must stop
    // resolving as a module export. An explicit alias is a table and already
    // owns the mapping.
    if (kind != ImportBinding::Kind::Module) {
      auto it = moduleByBindingPath_.find(visible);
      if (it != moduleByBindingPath_.end() && it->second == previous.module) {
        moduleByBindingPath_.erase(it);
      }
    }
    previous = ImportBinding{kind, module, false};
    return true;
  }
  if (implicitShortAlias && !previous.implicit) {
    // The explicit binding owns the name. A module alias keeps its own mapping;
    // a plain name or a namespace root does not name a table.
    if (previous.kind != ImportBinding::Kind::Module) {
      auto it = moduleByBindingPath_.find(visible);
      if (it != moduleByBindingPath_.end() && it->second == module) {
        moduleByBindingPath_.erase(it);
      }
    }
    return false;
  }
  // Two dotted imports with the same root are sibling modules of one package:
  // they share the namespace table, so the bindings merge instead of colliding.
  if (previous.kind == ImportBinding::Kind::Namespace &&
      kind == ImportBinding::Kind::Namespace) {
    return true;
  }

  std::string message = "'" + visible + "' is ambiguous between " + previous.module +
                        " and " + module;
  if (previous.kind == ImportBinding::Kind::Name && kind == ImportBinding::Kind::Name) {
    message += "; use '" + previous.module + "." + visible + "' or '" + module + "." +
               visible + "' to disambiguate";
  } else if (implicitShortAlias) {
    message += "; add 'as' to one of the imports to choose the short name";
  } else {
    message += "; rename one of the imports to disambiguate";
  }
  fail(message, line, col);
}

void Compiler::compileNameImport(const ImportedModule& module,
                                 const std::vector<std::string>& names, int line, int col) {
  materializeModule(module, line, col);

  for (const std::string& name : names) {
    // An enum is compile-time metadata, not a table entry: `registerImportedEnums`
    // already made it visible, and there is no value to bind.
    if (module.enums.find(name) != module.enums.end()) continue;
    // Conflict detection is centralised in `recordImportBinding`, so a
    // wildcard or selective name colliding with any other import form is
    // reported here, not only wildcard-vs-wildcard. This is the compile-time
    // guarantee that makes `.*` safe (no silent shadowing).
    if (!recordImportBinding(name, ImportBinding::Kind::Name, module.path, line, col)) continue;

    int table = allocReg();
    emit(OpCode::GETGLOBAL, table, addString("$module$" + module.path));
    int value = allocReg();
    emit(OpCode::GETTABLE, value, table, -addString(name) - 1);
    emitDeclareGlobal(value, importBindingName(name), false);
    declareGlobal(name, false);
    freeReg(nextReg_ - table);

    // A selected class also needs its generated field and method builders: the
    // child's constructor calls them directly. They are internal (`$` names),
    // so binding them here does not expose a user-visible name.
    for (const char* kind : {"fields", "methods"}) {
      const std::string helper = std::string("$class$") + kind + "$" + name;
      if (std::find(module.symbols.begin(), module.symbols.end(), helper) == module.symbols.end()) {
        continue;
      }
      if (!recordImportBinding(helper, ImportBinding::Kind::Name, module.path, line, col)) {
        continue;
      }
      int helperTable = allocReg();
      emit(OpCode::GETGLOBAL, helperTable, addString("$module$" + module.path));
      int helperValue = allocReg();
      emit(OpCode::GETTABLE, helperValue, helperTable, -addString(helper) - 1);
      emitDeclareGlobal(helperValue, importBindingName(helper), false);
      declareGlobal(helper, false);
      freeReg(nextReg_ - helperTable);
    }
  }
}

namespace {
// The types a C caller can pass and receive without an object model: a scalar,
// a NUL-terminated byte string, or an opaque handle. Everything else -- a
// `str`, an array, a map, a range, an error, a `Future`, a class or a struct --
// needs a convention this ABI does not define, so an `export fn` that mentions
// one is rejected instead of exported with a shape C cannot describe.
bool isExportTypeName(const std::string& name) {
  return name == "int" || name == "double" || name == "bool" || name == "cstring" || name == "ptr";
}
// A `ptr` is accepted as a parameter -- the caller's address is boxed into a
// handle Oskel can use -- but not as a return: the C caller would receive the
// arena handle, not the address it gave. A `cstring` has a real C spelling in
// both directions, so it stays.
bool isExportReturnTypeName(const std::string& name) {
  return name == "int" || name == "double" || name == "bool" || name == "cstring";
}
}  // namespace

void Compiler::compileFnDecl(const FnDeclStmt& fn, int line, int col) {
  currentLine_ = line;
  currentCol_ = col;
  if (fn.isAsm) compileAsmSignature(fn, line, col);
  // A constructor returns nothing by construction, and a `$`-prefixed name is a
  // proto the parser synthesized (`$class$fields$Counter`): neither has a
  // signature the author wrote. The lexer only accepts `$` identifiers in
  // internal mode, so a user cannot reach that escape by naming a function.
  const bool synthesized = fn.isClassConstructor || (!fn.name.empty() && fn.name[0] == '$');
  if (!synthesized) requireAnnotations(fn.params, fn.returnType, "fn '" + fn.name + "'", line, col);
  if (fn.isExport) {
    // `export fn` (PHASE 10.5): the function stays ordinary code, but its
    // signature must be one a C caller can spell, and the name must be unique
    // among the module's exports. Both are compile-time facts, so they are
    // reported here rather than at link time.
    for (const Param& param : fn.params) {
      if (!param.type.isPresent() || isExportTypeName(param.type.name)) continue;
      throw CompileError{"export fn '" + fn.name + "': parameter '" + param.name + "' has type '" +
                             param.type.name +
                             "', which a C caller cannot pass; an export takes int, double, "
                             "bool, cstring or ptr",
                         line, col};
    }
    if (fn.returnType.isPresent() && fn.returnType.name != "void" &&
        !isExportReturnTypeName(fn.returnType.name)) {
      throw CompileError{"export fn '" + fn.name + "': return type '" + fn.returnType.name +
                             "' cannot cross the C boundary; an export returns int, double, "
                             "bool, cstring or nothing",
                         line, col};
    }
    if (!fn.params.empty() && fn.params.back().variadic) {
      throw CompileError{
          "export fn '" + fn.name + "' cannot be variadic: a C caller needs a fixed signature",
          line, col};
    }
    for (const ExportedFunction& existing : bc_.exportedFns) {
      if (existing.name == fn.name) {
        throw CompileError{"export fn '" + fn.name + "' is exported twice", line, col};
      }
    }
    ExportedFunction entry;
    entry.name = fn.name;
    entry.returnType = fn.returnType.isPresent() ? fn.returnType.name : std::string("void");
    for (const Param& param : fn.params) entry.paramTypes.push_back(param.type.name);
    bc_.exportedFns.push_back(std::move(entry));
  }
  int reg = allocReg();
  // The body of a deprecated function may call itself (directly, or through a
  // closure it creates); that is recursion, not a use the author can remove, so
  // the warning is suppressed while it is compiled.
  if (fn.deprecation.present) deprecatedBodies_.push_back(fn.name);
  if (fn.isNative) {
    // A `native fn` has no body: it binds the name to the function the host
    // registered under the same name (the registry `registerBuiltins` fills).
    // `GETGLOBAL` reports a clear error at run time when the host does not
    // provide it, which for a module means when the module is loaded. No
    // opcode is added and no proto is compiled. Its signature must be a host
    // signature, so a union (PHASE 6.7.4) is rejected here.
    for (const Param& param : fn.params) {
      rejectUnionForFfi(param.type, "parameter of native function '" + fn.name + "'", line, col);
    }
    rejectUnionForFfi(fn.returnType, "return type of native function '" + fn.name + "'", line, col);
    // Record the name on the proto. The declaration reads the name and stores
    // it, the same shape as a self-assignment (`var x = x;`), so the AOT backend
    // needs this list to tell a host binding (which it resolves from a stub, or
    // reports only when read) from a genuine self-read (always a run-time
    // error).
    bc_.nativeFns.push_back(fn.name);
    emit(OpCode::GETGLOBAL, reg, addString(fn.name));
  } else if (fn.isAsync) {
    int factory = compileAsyncFunctionValue(fn.name, fn.params, fn.body, line, col, fn.returnType,
                                            std::string());
    emit(OpCode::MOVE, reg, factory);
    freeReg();
  } else {
    int child = compileFunctionProto(fn.name, fn.params, fn.body, line, col, fn.returnType,
                                     std::string(), false);
    emit(OpCode::CLOSURE, reg, child);
  }
  if (fn.deprecation.present) deprecatedBodies_.pop_back();

  if (inGlobalScope()) {
    // Top-level functions are globals; the interpreter hoists them in the global
    // scope, where they persist across REPL entries.
    emitDeclareGlobal(reg, fn.name, false);
    declareGlobal(fn.name, false);
    declareGlobalType(fn.name, TypeRef{"function", false});
    userGlobals_.insert(fn.name);
    // A `class` desugared into this declaration: record the name so the REPL
    // can accept it as a type annotation in a later entry (a class is erased,
    // so the parser cannot tell otherwise).
    if (fn.isClassConstructor) {
      classNames_.insert(fn.name);
    }
    // Keep the signature table in step with the binding that actually wins: a
    // native keeps its signature, any other global of the same name drops it.
    if (fn.isNative) {
      nativeSigs_[fn.name] = NativeSig{fn.params, fn.returnType, fn.mustUse, fn.cVariadic};
      // A native's type is its declared signature; the call path above already
      // covers it, so the user-function table must not shadow that.
      functionReturnTypes_.erase(fn.name);
      asyncReturnTypes_.erase(fn.name);
      functionParams_.erase(fn.name);
      functionTypeParams_.erase(fn.name);
    } else {
      if (fn.isAsync) {
        // An async function returns `Future` at the call site; its annotation
        // is the payload, kept for `await f()`.
        functionReturnTypes_[fn.name] = TypeRef{"Future", false};
        asyncReturnTypes_[fn.name] = fn.returnType;
      } else {
        asyncReturnTypes_.erase(fn.name);
        if (fn.returnType.isPresent()) {
          functionReturnTypes_[fn.name] = fn.returnType;
        } else {
          functionReturnTypes_.erase(fn.name);
        }
      }
      // The parameters are recorded even when none carries an annotation: the
      // arity check needs the count, and `checkUserCall` skips an unannotated
      // parameter's type. A function defined inside another body is *not*
      // global, so its entry must not leak a signature to the enclosing scope.
      functionParams_[fn.name] = fn.params;
      if (fn.typeParams.empty()) {
        functionTypeParams_.erase(fn.name);
      } else {
        functionTypeParams_[fn.name] = fn.typeParams;
      }
      nativeSigs_.erase(fn.name);
    }
    // `@MustUse` (PHASE 6.7.5) is tracked separately from the signature: a
    // native carries it in `NativeSig`, any other global in this set.
    if (fn.mustUse) {
      mustUseGlobals_.insert(fn.name);
    } else {
      mustUseGlobals_.erase(fn.name);
    }
    // `@Deprecated` is tracked for every global function, natives included.
    // The binding that wins is the one whose declaration was compiled last.
    if (fn.deprecation.present) {
      deprecatedGlobals_[fn.name] = fn.deprecation;
    } else {
      deprecatedGlobals_.erase(fn.name);
    }
  } else {
    // Local declaration: a frame slot holding the closure value (PHASE 6b).
    // `compileBlockBody` reserves the slot so mutual recursion resolves and a
    // later declaration can reuse the same cell; fill it in place.
    if (fn.predeclaredSlot >= 0) {
      int slot = fn.predeclaredSlot;
      if (boxLocals_) {
        emitBoxedLocalWrite(slot, reg, currentLine_, currentCol_);
      } else {
        emit(OpCode::SETLOCAL, reg, slot);
      }
      LocalVar var{fn.name, slot, false, TypeRef{"function", false}, fn.isNative, fn.mustUse};
      var.deprecation = fn.deprecation;
      var.boxed = boxLocals_;
      scopes_.back().vars[fn.name] = var;
    } else {
      auto existing = scopes_.back().vars.find(fn.name);
      if (existing != scopes_.back().vars.end()) {
        if (existing->second.boxed) {
          emitBoxedLocalWrite(existing->second.slot, reg, currentLine_, currentCol_);
        } else {
          emit(OpCode::SETLOCAL, reg, existing->second.slot);
        }
        existing->second.isNative = fn.isNative;
        existing->second.isMustUse = fn.mustUse;
        existing->second.deprecation = fn.deprecation;
      } else {
        int slot = declareLocal(fn.name, false, TypeRef{"function", false});
        if (boxLocals_) {
          int box = emitBoxNew(reg, currentLine_, currentCol_);
          emit(OpCode::DECLLOCAL, box, slot);
          freeReg();
        } else {
          emit(OpCode::DECLLOCAL, reg, slot);
        }
        scopes_.back().vars[fn.name].isNative = fn.isNative;
        scopes_.back().vars[fn.name].isMustUse = fn.mustUse;
        scopes_.back().vars[fn.name].deprecation = fn.deprecation;
      }
    }
  }
  freeReg();
}

// A `struct` declaration is pure compile-time metadata: it emits no bytecode.
// It records the field names and their optional types so a later `Name { ... }`
// literal can be checked against them. The declaration is module-level (the
// parser rejects a nested one), so a plain insert is enough; a duplicate name
// is already rejected by the parser.
void Compiler::compileStructDecl(const StructDeclStmt& decl, int line, int col) {
  // A struct is an FFI-crossable data type, so a field cannot be a union: the
  // union has no C representation and `resolveTypeSpec` reads only the primary
  // name, which would silently marshal the wrong width. Rejected here, at the
  // declaration, so the error names the field rather than surfacing later in an
  // extern signature (PHASE 6.7.4).
  for (const StructField& field : decl.fields) {
    if (field.type.isUnion()) {
      fail("field '" + field.name + "' of struct '" + decl.name + "' cannot have union type '" +
               describeType(field.type) + "': a struct can cross the C boundary",
           line, col);
    }
  }
  // An import binding must not share the struct's name. Within one chunk
  // `recordImportBinding` already reports this (every struct is pre-registered
  // before the imports compile); this check covers the REPL, where the import
  // and the struct arrive in different entries (docs/language.md §18.3).
  if (importedNames_.find(decl.name) != importedNames_.end()) {
    fail("'" + decl.name + "' is ambiguous between struct '" + decl.name + "' and module '" +
             importedNames_[decl.name].module + "'; rename one of them to disambiguate",
         line, col);
  }
  structDefs_[decl.name] = decl.fields;
  if (!decl.typeParams.empty()) {
    structTypeParams_[decl.name] = decl.typeParams;
  } else {
    structTypeParams_.erase(decl.name);
  }
}

// Registers every `struct` declared directly in `block` before anything else in
// it is compiled. Function declarations are hoisted and compiled first, so
// without this pass a hoisted function that builds a struct literal would not
// yet see the shape when its body is compiled.
void Compiler::registerStructDecls(const BlockStmt& block) {
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* decl = std::get_if<StructDeclStmt>(&child->node)) {
      structDefs_[decl->name] = decl->fields;
      if (!decl->typeParams.empty()) {
        structTypeParams_[decl->name] = decl->typeParams;
      } else {
        structTypeParams_.erase(decl->name);
      }
    }
  }
}

// Registers every `enum` declared directly in `block` before anything else in
// it is compiled. The declaration emits no bytecode; recording the members here
// lets a hoisted function resolve `Color.RED` (or a bare `RED` in a `case`
// label) whatever the declaration order.
void Compiler::registerEnumDecls(const BlockStmt& block) {
  for (const auto& child : block.stmts) {
    if (!child) continue;
    const auto* decl = std::get_if<EnumDeclStmt>(&child->node);
    if (!decl) continue;
    // A struct or class of the same name would make `Name.MEMBER` and
    // `Name { ... }` / `Name(...)` mean different things. The parser rejects
    // this within one file; this covers a REPL session, where the earlier
    // declaration came from another entry.
    if (structDefs_.find(decl->name) != structDefs_.end()) {
      fail("'" + decl->name + "' is already declared as a struct", child->line, child->col);
    }
    if (classNames_.find(decl->name) != classNames_.end()) {
      fail("'" + decl->name + "' is already declared as a class", child->line, child->col);
    }
    // A redefinition in a later REPL entry replaces the enum. Remove the old
    // members from the bare-name index first, so a member the new declaration
    // no longer has does not stay ambiguously visible.
    auto previous = enumMembers_.find(decl->name);
    if (previous != enumMembers_.end()) {
      for (const EnumMember& member : previous->second) {
        auto owners = enumMemberOwners_.find(member.name);
        if (owners == enumMemberOwners_.end()) continue;
        owners->second.erase(
            std::remove(owners->second.begin(), owners->second.end(), decl->name),
            owners->second.end());
        if (owners->second.empty()) enumMemberOwners_.erase(owners);
      }
    }
    enumNames_.insert(decl->name);
    enumMembers_[decl->name] = decl->members;
    for (const EnumMember& member : decl->members) {
      enumMemberOwners_[member.name].push_back(decl->name);
    }
  }
}

void Compiler::registerImportedEnums(const BlockStmt& block) {
  auto isPublic = [](const std::string& name) {
    return !name.empty() && name[0] != '_';
  };
  auto registerOne = [&](const std::string& visible,
                         const std::vector<EnumMember>& members, bool bare) {
    if (visible.empty() || !isPublic(visible)) return;
    // A declaration wins over an import, exactly like a declared binding.
    if (enumNames_.count(visible) != 0 || structDefs_.count(visible) != 0 ||
        classNames_.count(visible) != 0) {
      return;
    }
    enumNames_.insert(visible);
    enumMembers_[visible] = members;
    if (bare) {
      for (const EnumMember& member : members) {
        auto& owners = enumMemberOwners_[member.name];
        if (std::find(owners.begin(), owners.end(), visible) == owners.end()) {
          owners.push_back(visible);
        }
      }
    }
  };

  for (const auto& child : block.stmts) {
    if (!child) continue;
    const auto* import = std::get_if<ImportStmt>(&child->node);
    if (!import) continue;
    // Read the module's enum declarations through the scanner the parser
    // already uses. Loading the module here would run its body's imports into
    // the shared "materialized" set before the importing chunk materializes
    // them, which would leave the hidden global unbound (the module body is
    // compiled once and shared, but the hidden global is what every reader
    // names). The import statement loads it later.
    if (!enumScanner_) continue;
    const auto enums = enumScanner_(import->module);
    if (enums.empty()) continue;
    if (import->mode == ImportStmt::Mode::Selective) {
      for (const std::string& name : import->names) {
        if (!isPublic(name)) continue;
        auto found = enums.find(name);
        if (found != enums.end()) registerOne(name, found->second, true);
      }
      continue;
    }
    if (import->mode == ImportStmt::Mode::Wildcard) {
      for (const auto& entry : enums) registerOne(entry.first, entry.second, true);
      continue;
    }
    // Qualified (optionally aliased): `geom.Color`, `g.Color`, `pkg.geom.Color`.
    const std::string bindingPath = import->alias.empty() ? import->module : import->alias;
    for (const auto& entry : enums) {
      registerOne(bindingPath + "." + entry.first, entry.second, false);
    }
    if (import->alias.empty()) {
      const std::size_t dot = import->module.rfind('.');
      if (dot != std::string::npos) {
        const std::string shortName = import->module.substr(dot + 1);
        if (shortName != import->module.substr(0, import->module.find('.'))) {
          for (const auto& entry : enums) {
            registerOne(shortName + "." + entry.first, entry.second, false);
          }
        }
      }
    }
  }
}

// Registers the `struct` shapes the block's imports bind. A struct is
// compile-time metadata, so an imported one is invisible to `structDefs_` until
// this runs: a literal of it would be rejected as an unknown struct and an
// `extern "C"` signature naming it would be marshalled as a scalar. The rules
// match `registerImportedEnums`: a selective or wildcard import exposes the
// names bare, a qualified or aliased one as `<binding>.<Name>`, and a local
// declaration of the same name wins.
void Compiler::registerImportedStructs(const BlockStmt& block) {
  if (!structScanner_) return;
  auto registerOne = [&](const std::string& visible, const Parser::StructInfo& info) {
    if (visible.empty()) return;
    if (structDefs_.count(visible) != 0 || classNames_.count(visible) != 0 ||
        enumNames_.count(visible) != 0) {
      return;
    }
    structDefs_[visible] = info.fields;
    if (!info.typeParams.empty()) {
      structTypeParams_[visible] = info.typeParams;
    } else {
      structTypeParams_.erase(visible);
    }
  };
  for (const auto& child : block.stmts) {
    if (!child) continue;
    const auto* import = std::get_if<ImportStmt>(&child->node);
    if (!import) continue;
    // Read the shapes through the cached scanner the parser already uses. Loading
    // the module here would run its body's imports before the import statement
    // does (see `registerImportedEnums`).
    const auto structs = structScanner_(import->module);
    if (structs.empty()) continue;
    if (import->mode == ImportStmt::Mode::Selective) {
      for (const std::string& name : import->names) {
        if (name.empty() || name[0] == '_') continue;
        auto found = structs.find(name);
        if (found != structs.end()) registerOne(name, found->second);
      }
      continue;
    }
    if (import->mode == ImportStmt::Mode::Wildcard) {
      for (const auto& entry : structs) {
        if (entry.first.empty() || entry.first[0] == '_') continue;
        registerOne(entry.first, entry.second);
      }
      continue;
    }
    // Qualified (optionally aliased): `geom.Point`, `g.Point`, `pkg.geom.Point`.
    const std::string bindingPath = import->alias.empty() ? import->module : import->alias;
    for (const auto& entry : structs) {
      if (entry.first.empty() || entry.first[0] == '_') continue;
      registerOne(bindingPath + "." + entry.first, entry.second);
    }
    if (import->alias.empty()) {
      const std::size_t dot = import->module.rfind('.');
      if (dot != std::string::npos) {
        const std::string shortName = import->module.substr(dot + 1);
        if (shortName != import->module.substr(0, import->module.find('.'))) {
          for (const auto& entry : structs) {
            if (entry.first.empty() || entry.first[0] == '_') continue;
            registerOne(shortName + "." + entry.first, entry.second);
          }
        }
      }
    }
  }
}

// Collects the top-level binding names of `block` before anything is emitted.
// A declared binding shadows a bare enum member, so resolving `RED` must not
// depend on whether the declaration was compiled before the use (a hoisted
// function is compiled first, but the binding it refers to is a global that is
// assigned later).
void Compiler::registerDeclaredGlobals(const BlockStmt& block) {
  auto add = [&](const std::string& name) {
    if (!name.empty()) declaredGlobals_.insert(name);
  };
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* let = std::get_if<LetStmt>(&child->node)) {
      add(let->name);
    } else if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      add(fn->name);
    } else if (const auto* ext = std::get_if<ExternBlockStmt>(&child->node)) {
      for (const FnDeclStmt& decl : ext->decls) add(decl.name);
    } else if (const auto* import = std::get_if<ImportStmt>(&child->node)) {
      if (!import->alias.empty()) {
        add(import->alias);
      } else if (import->mode == ImportStmt::Mode::Selective) {
        for (const std::string& name : import->names) add(name);
      } else if (import->mode == ImportStmt::Mode::Qualified) {
        // `import std.math;` binds the root `std`; a later component is read
        // through it, so only the root can shadow a bare enum member.
        add(import->module.substr(0, import->module.find('.')));
      }
    }
  }
}

// Registers every `class` declared directly in `block` before anything else in
// it is compiled. A class is erased to a constructor `fn`, so the declaration
// that carries the fields is that `fn`; recording the shape here means a
// method body compiled as part of the hoisting pass already sees it.
void Compiler::registerClassDecls(const BlockStmt& block) {
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (fn->isClassConstructor) {
        classDefs_[fn->name] = fn->classFields;
        classMethodDefs_[fn->name] = fn->classMethods;
        classAncestors_[fn->name] = fn->classAncestors;
        classInterfaces_[fn->name] = fn->classInterfaces;
        if (fn->classInfo) classInfos_[fn->name] = *fn->classInfo;
        classNames_.insert(fn->name);
      }
    }
  }
}

// Registers every `native fn` declared directly in `block` before anything else
// in it is compiled. A hoisted function is compiled first, so without this pass
// a call to a native declared later in the file would not be checked.
void Compiler::registerNativeDecls(const BlockStmt& block) {
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (fn->isNative) {
        nativeSigs_[fn->name] = NativeSig{fn->params, fn->returnType, fn->mustUse, fn->cVariadic};
      }
    } else if (const auto* ext = std::get_if<ExternBlockStmt>(&child->node)) {
      // An `extern "C"` declaration is a native, so a hoisted function that
      // calls one is checked against its signature exactly like `native fn`.
      for (const FnDeclStmt& decl : ext->decls) {
        nativeSigs_[decl.name] = NativeSig{decl.params, decl.returnType, false, decl.cVariadic};
      }
    }
  }
}

// Registers the name of every top-level immutable `let`/`const` binding of
// `block` before anything in it is compiled. A hoisted function is compiled
// first, so without this pass a `case` label that names a top-level `const`
// declared later in the file would not be recognized as a fixed value. A later
// mutable binding of the same name clears the entry (see `declareGlobal`), so
// the pass does not change which binding wins.
void Compiler::registerGlobalConstDecls(const BlockStmt& block) {
  if (!inGlobalScope()) return;
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* let = std::get_if<LetStmt>(&child->node)) {
      if (let->kind != Tok::Var) globalConsts_.insert(let->name);
    }
  }
}

// Registers the `@MustUse` flag of every non-native function declared directly
// in `block`, for the same reason `registerNativeDecls` registers the natives:
// a function is compiled (and so its calls are checked) before the declarations
// that appear later in the file, and the flag must already be known then. A
// later binding of the same name clears the entry (see `compileFnDecl` and
// `compileLet`), so the pass does not change which binding wins.
void Compiler::registerMustUseDecls(const BlockStmt& block) {
  // Only top-level (global) functions live in `mustUseGlobals_`; a block-local
  // function carries its flag on its `LocalVar`, and a module's functions are
  // locals of the module frame, so neither belongs in the global set.
  if (!inGlobalScope()) return;
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (!fn->isNative && fn->mustUse) mustUseGlobals_.insert(fn->name);
    }
  }
}

// The `@Deprecated` counterpart of `registerMustUseDecls`. A native is included
// here, because its flag lives in this set rather than in `NativeSig`.
void Compiler::registerDeprecatedDecls(const BlockStmt& block) {
  if (!inGlobalScope()) return;
  for (const auto& child : block.stmts) {
    if (!child) continue;
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (fn->deprecation.present) deprecatedGlobals_[fn->name] = fn->deprecation;
    }
  }
}

// `asm fn` (PHASE 13) is a native binding whose implementation is machine
// code. The compiler validates the C-ABI signature with the same rules as
// `extern "C"` and records the body on the proto for the AOT backend; the
// `native fn` path that follows emits the `GETGLOBAL`/`SETGLOBAL` binding and
// registers the signature for call-site checking. The VM and WebAssembly never
// execute the body: the VM seeds a trap and WebAssembly rejects a used one.
//
// The AOT prologue normalizes the target ABI into a target-neutral body
// contract: integer/pointer/callback parameters use the GPRs, float/double
// parameters use the SSE registers, a struct parameter arrives as a pointer to
// a private copy in the next GPR, a struct return uses `r10` as its buffer
// pointer, and a C variadic exposes its tail through `r11` (frame) and `r12`
// (count). The compiler only rejects shapes the FFI vocabulary cannot describe;
// the register budget and the aggregate layout are checked while lowering.
void Compiler::compileAsmSignature(const FnDeclStmt& fn, int line, int col) {
  std::vector<ffi::TypeSpec> paramTypes;
  paramTypes.reserve(fn.params.size());
  for (const Param& param : fn.params) {
    if (param.variadic) {
      fail("asm function '" + fn.name +
               "' cannot use a rest parameter; use a bare '...' for a C variadic",
           line, col);
    }
    rejectUnionForFfi(param.type, "parameter of asm function '" + fn.name + "'", line, col);
    ffi::TypeSpec spec = resolveTypeSpec(param.type);
    if (!spec.isStruct && !spec.isCallback) {
      if (ffi::ParamClass ignored = ffi::ParamClass::Int;
          !ffi::classifyParam(spec.scalarType, ignored)) {
        fail("asm function '" + fn.name + "': unsupported parameter type '" + spec.scalarType + "'",
             line, col);
      }
    }
    paramTypes.push_back(std::move(spec));
  }
  rejectUnionForFfi(fn.returnType, "return type of asm function '" + fn.name + "'", line, col);
  ffi::TypeSpec returnType = resolveTypeSpec(fn.returnType);
  if (returnType.isCallback) {
    fail("asm function '" + fn.name + "': a callback cannot be a return type", line, col);
  }
  if (!returnType.isStruct && !returnType.scalarType.empty() && returnType.scalarType != "void") {
    ffi::ReturnClass ret = ffi::ReturnClass::Int;
    if (!ffi::classifyReturn(returnType.scalarType, ret)) {
      fail(
          "asm function '" + fn.name + "': unsupported return type '" + returnType.scalarType + "'",
          line, col);
    }
  }
  const std::string problem =
      ffi::validateSignature(paramTypes, returnType, fn.cVariadic, abiCapabilities_);
  if (!problem.empty()) fail("asm function '" + fn.name + "': " + problem, line, col);
  // An `asm fn` and an `extern "C"` symbol share one name space: the engine and
  // the AOT backend bind a name once, so two declarations with different
  // signatures would silently use the wrong one.
  const std::string signature = ffi::canonicalSignature(paramTypes, returnType, fn.cVariadic);
  auto previous = externSignatures_.find(fn.name);
  if (previous != externSignatures_.end() && previous->second != signature) {
    fail("asm function '" + fn.name + "' conflicts with another declaration of the same name (" +
             previous->second + " and " + signature + ")",
         line, col);
  }
  externSignatures_[fn.name] = signature;
  bc_.asmFns.push_back(
      AsmFunction{fn.name, std::move(paramTypes), std::move(returnType), fn.cVariadic, fn.asmBody});
}

// An `extern "C" { ... }` block emits no bytecode of its own: each declaration
// binds its name to the C symbol of the same name, exactly like a top-level
// `native fn`. The block is pure compile-time metadata (the ABI string is
// validated by the parser), so this validates each signature, records it in
// `bc_.externs` for the engine to resolve, and then follows the `native fn`
// path so the call site is type-checked and the binding is emitted.
void Compiler::compileExternBlock(const ExternBlockStmt& block, int line, int col) {
  for (const FnDeclStmt& fn : block.decls) {
    std::vector<ffi::TypeSpec> paramTypes;
    paramTypes.reserve(fn.params.size());
    for (const Param& param : fn.params) {
      rejectUnionForFfi(param.type, "parameter of extern \"C\" function '" + fn.name + "'", line,
                        col);
      paramTypes.push_back(resolveTypeSpec(param.type));
    }
    rejectUnionForFfi(fn.returnType, "return type of extern \"C\" function '" + fn.name + "'",
                      line, col);
    const ffi::TypeSpec returnType = resolveTypeSpec(fn.returnType);
    std::string problem = ffi::validateSignature(paramTypes, returnType, fn.cVariadic,
                                                 abiCapabilities_);
    if (!problem.empty()) {
      fail("extern \"C\" function '" + fn.name + "': " + problem, line, col);
    }
    // Two declarations of one C symbol must agree: the engine binds the name to
    // a single marshalling thunk built from the last declaration, so a mismatch
    // would silently make an earlier call go through the wrong signature. The
    // table is session-wide (it is not reset per module), so the check also
    // catches a conflict between two imported modules, not just one file.
    const std::string signature = ffi::canonicalSignature(paramTypes, returnType, fn.cVariadic);
    auto previous = externSignatures_.find(fn.name);
    if (previous != externSignatures_.end() && previous->second != signature) {
      fail("extern \"C\" symbol '" + fn.name + "' is declared with two different signatures (" +
               previous->second + " and " + signature + ")",
           line, col);
    }
    externSignatures_[fn.name] = signature;
    // The engine reads this to resolve the symbol and build the marshalling
    // thunk; the compiler stays free of any host/ABI dependency (§2 boundary).
    ExternSymbol symbol{fn.name, std::move(paramTypes), returnType};
    symbol.variadic = fn.cVariadic;
    bc_.externs.push_back(std::move(symbol));
    compileFnDecl(fn, line, col);
  }
}

bool Compiler::sourceRequestsLooseTypes(const std::string& source) {
  // Only a comment line near the top counts, and the marker must *start* that
  // comment: a header that merely mentions it (documentation, a backlog
  // reference) must not opt the file out, and a trailing comment after code is
  // not a header.
  std::size_t offset = 0;
  for (int line = 0; line < 10 && offset <= source.size(); ++line) {
    const std::size_t end = source.find('\n', offset);
    std::string text =
        source.substr(offset, end == std::string::npos ? std::string::npos : end - offset);
    offset = end == std::string::npos ? source.size() + 1 : end + 1;
    const std::size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos) continue;
    text.erase(0, first);
    if (text.rfind("//", 0) != 0) continue;
    text.erase(0, 2);
    const std::size_t body = text.find_first_not_of(" \t");
    if (body != std::string::npos) text.erase(0, body);
    if (text.rfind("oskel: loose-types", 0) == 0) return true;
  }
  return false;
}

// Strict mode: the signature rule the language is migrating to. `any` is the
// one spelling that keeps a value dynamic, so a missing annotation is never a
// synonym for it -- the error asks for the word, because the difference is what
// a backend specializes on.
void Compiler::requireAnnotations(const std::vector<Param>& params, const TypeRef& returnType,
                                  const std::string& what, int line, int col,
                                  bool requireReturnType) {
  if (!strictTypes_) return;
  for (const Param& param : params) {
    if (param.type.isPresent()) continue;
    fail("parameter '" + param.name + "' of " + what +
             " needs a type annotation in strict mode (write ': any' for a dynamic value)",
         line, col);
  }
  // A lambda has no `: ret` position in the grammar, so its return type is
  // inferred from the body; only a named signature can be asked for one.
  if (requireReturnType && !returnType.isPresent()) {
    fail(what +
             " needs a return type annotation in strict mode (write ': void' when it "
             "returns nothing, or ': any' for a dynamic value)",
         line, col);
  }
}

// A union type is a compile-time-only construct (PHASE 6.7.4). It has no C
// representation, so it is rejected wherever a type must cross the FFI
// boundary: `extern "C"` signatures and struct fields that an extern passes by
// value. The message names the position so the fix is obvious.
void Compiler::rejectUnionForFfi(const TypeRef& type, const std::string& position, int line,
                                 int col) {
  if (type.isUnion()) {
    fail("union type '" + describeType(type) + "' cannot be used as " + position +
             ": it has no C representation",
         line, col);
  }
}

// Resolves an `extern "C"` parameter/return type to a `TypeSpec`: a struct
// name becomes its field list (a nested struct is rejected by the FFI layout),
// a callback signature becomes a function-pointer spec, and anything else
// stays a scalar. The compiler only looks names up in `structDefs_`; the ABI
// decision lives in `ffi_types.h`.
ffi::TypeSpec Compiler::resolveTypeSpec(const TypeRef& type) {
  ffi::TypeSpec spec;
  // Resolves a struct body recursively, so a field may name another struct by
  // value. `stack` catches a cycle: a struct that contains itself has no finite
  // C layout, so it is rejected instead of recursing until the compiler dies.
  auto resolveFields = [&](auto&& self, const std::string& name,
                           std::vector<ffi::FfiField>& out, std::vector<std::string>& stack) -> void {
    auto definition = structDefs_.find(name);
    if (definition == structDefs_.end()) return;
    if (std::find(stack.begin(), stack.end(), name) != stack.end()) {
      fail("struct '" + name +
               "' contains itself by value and cannot cross the C boundary",
           currentLine_, currentCol_);
    }
    stack.push_back(name);
    for (const StructField& field : definition->second) {
      ffi::FfiField resolved;
      resolved.name = field.name;
      resolved.type = field.type.name;
      if (structDefs_.find(resolved.type) != structDefs_.end()) {
        self(self, resolved.type, resolved.fields, stack);
      }
      out.push_back(std::move(resolved));
    }
    stack.pop_back();
  };
  if (type.isCallback()) {
    spec.isCallback = true;
    spec.callbackParams = type.callbackParams;
    // A callback parameter may name a struct by value (PHASE 7f.13). Resolve
    // it here so the runtime and the AOT backend see the same fields the
    // declaration named; a scalar keeps its spelling.
    for (const std::string& paramName : type.callbackParams) {
      ffi::TypeSpec param;
      auto paramDef = structDefs_.find(paramName);
      if (!paramName.empty() && paramDef != structDefs_.end()) {
        param.isStruct = true;
        std::vector<std::string> stack;
        resolveFields(resolveFields, paramName, param.fields, stack);
      } else {
        param.scalarType = paramName;
      }
      spec.callbackParamSpecs.push_back(std::move(param));
    }
    // A callback return is usually a scalar, but it may name a struct
    // (PHASE 6.6): resolve the name to its field list so the runtime can build
    // the return `ffi_type`, exactly as a struct parameter does.
    const std::string& returnName = type.callbackReturn;
    auto returnDef = structDefs_.find(returnName);
    if (!returnName.empty() && returnName != "void" && returnDef != structDefs_.end()) {
      spec.callbackReturnsStruct = true;
      std::vector<std::string> stack;
      resolveFields(resolveFields, returnName, spec.callbackReturnFields, stack);
    } else {
      spec.callbackReturn = returnName.empty() ? "void" : returnName;
    }
    return spec;
  }
  const std::string& typeName = type.name;
  auto definition = structDefs_.find(typeName);
  if (typeName.empty() || definition == structDefs_.end()) {
    spec.scalarType = typeName;
    return spec;
  }
  spec.isStruct = true;
  std::vector<std::string> stack;
  resolveFields(resolveFields, typeName, spec.fields, stack);
  return spec;
}

void Compiler::compileReturn(const ReturnStmt& stmt) {
  if (!inFunction_) fail("'return' outside of a function", currentLine_, currentCol_);
  // A `return` inside a `defer` block is rejected: the block is inlined at the
  // scope exit, so returning from it would re-enter the teardown and could
  // recurse forever. A nested function inside the deferred body clears
  // `deferStack_`, so its own `return` is still allowed.
  if (!deferStack_.empty()) {
    fail("'return' is not allowed inside a 'defer' block", currentLine_, currentCol_);
  }

  int reg;
  if (stmt.value) {
    if (currentReturnType_.isPresent() && currentReturnType_.name == "void") {
      fail("cannot return a value from a function declared to return 'void'; "
           "use a bare 'return;'",
           stmt.value->line, stmt.value->col);
    }
    // Check the returned value against the declared return type (PHASE 6.5),
    // when both are known. Types are metadata only: the check never changes
    // the emitted code.
    if (currentReturnType_.isPresent()) {
      TypeRef valueType = inferExprType(*stmt.value);
      checkAssignable(valueType, currentReturnType_, "the return type", stmt.value->line,
                      stmt.value->col);
    }
    reg = compileExpr(*stmt.value);
  } else {
    if (currentReturnType_.isPresent() && currentReturnType_.name != "any" &&
        currentReturnType_.name != "void" && !currentReturnType_.nullable) {
      fail("cannot return 'nil' from a function declared to return '" +
               describeType(currentReturnType_) + "' (use '" + currentReturnType_.name + "?')",
           currentLine_, currentCol_);
    }
    reg = allocReg();
    emit(OpCode::LOADK, reg, addConstant(Value()));
  }
  // Leaving the function exits every scope in it, so every deferred block runs
  // (LIFO) before the RETURN. The value stays live in `reg` while they run, so
  // the deferred blocks cannot change what the function returns. This is also
  // why `defer` needs no opcode and no VM support: the blocks are inlined here.
  emitDeferredBlocks(1);
  // An `async fn` returns a future, not the payload: wrap the value after the
  // deferred blocks so they cannot change what the future carries. The wrap is
  // ordinary map construction, so the VM, AOT and WASM agree by construction.
  if (currentAsyncBody_) reg = compileMakeStatus("done", reg, currentLine_, currentCol_);
  // A `return` at the top level of a function body is followed by the
  // implicit epilogue emitted in `compileFunctionProto`. Skipping the second
  // RETURN when the last instruction already returns keeps the frame stack
  // consistent: a duplicate RETURN would pop the caller's frame too (PHASE 6b).
  const bool alreadyReturns = !bc_.code.empty() &&
                              bc_.code.back().op == OpCode::RETURN &&
                              bc_.code.back().a == reg && !lastWasConditionalReturn_;
  if (!alreadyReturns) emit(OpCode::RETURN, reg);
  freeReg();
}

// The declared type as the proto carries it (PHASE 7h). The annotation is
// checked and then erased from the code, but the backends only see the proto, so
// the declared contract travels in the side table instead of dying here.
static TypeDesc toTypeDesc(const TypeRef& type) {
  TypeDesc desc;
  if (!type.isPresent()) return desc;
  desc.name = type.name;
  desc.nullable = type.nullable;
  desc.alternatives = type.alternatives;
  return desc;
}

int Compiler::compileFunctionProto(const std::string& name, const std::vector<Param>& params,
                                   const StmtPtr& body, int line, int col,
                                   const TypeRef& returnType, const std::string& ownerClass,
                                   bool isAsync, bool asyncBody) {
  // Save the parent chunk and its compilation state. Functions are compiled
  // into their own proto with fresh registers, locals, scopes and loops.
  Bytecode parent = std::move(bc_);
  // The narrowing of the enclosing frame does not apply to this body: its local
  // slots restart at zero, and the body may run after the branch that narrowed
  // a variable has exited.
  NarrowingState parentNarrowing = std::move(narrowing_);
  narrowing_ = NarrowingState{};
  auto parentUpvalueNames = std::move(currentUpvalueNames_);
  const int parentNextReg = nextReg_;
  const int parentMaxReg = maxReg_;
  const int parentNextLocal = nextLocal_;
  const int parentMaxLocal = maxLocal_;
  std::vector<Scope> parentScopes = std::move(scopes_);
  std::vector<Loop> parentLoops = std::move(loops_);
  std::vector<DeferCtx> parentDeferStack = std::move(deferStack_);
  const int parentLine = currentLine_;
  const int parentCol = currentCol_;
  const bool parentInFunction = inFunction_;
  const TypeRef parentReturnType = currentReturnType_;
  const bool parentIsAsync = currentIsAsync_;
  const bool parentAsyncBody = currentAsyncBody_;
  const bool parentBoxLocals = boxLocals_;
  std::vector<AsyncSuspendPoint> parentSuspendPoints = std::move(suspendPoints_);
  const int parentAsyncScratchBase = asyncScratchBase_;
  const int parentAsyncBodyStart = asyncBodyStart_;
  const std::string parentOwnerClass = std::move(currentOwnerClass_);

  bc_ = Bytecode{};
  bc_.name = name;
  bc_.numParams = static_cast<int>(params.size());
  // A trailing `rest...` parameter makes the function variadic: the frame takes
  // `numParams - 1` or more arguments and the VM binds the last slot to an
  // array of the extras (PHASE 6.5). The parser guarantees it is the last one.
  bc_.variadic = !params.empty() && params.back().variadic;
  // The declared types travel with the proto (PHASE 7h); see `TypeDesc`.
  bc_.paramTypes.reserve(params.size());
  for (const Param& param : params) bc_.paramTypes.push_back(toTypeDesc(param.type));
  if (bc_.variadic) bc_.paramTypes.back() = TypeDesc{};
  bc_.returnType = toTypeDesc(returnType);
  currentUpvalueNames_.clear();
  nextReg_ = 0;
  maxReg_ = 0;
  nextLocal_ = 0;
  maxLocal_ = 0;
  scopes_.clear();
  loops_.clear();
  // A function body is a fresh `defer` boundary: a `return` inside it belongs
  // to this function, so any outer `defer` context must not reject it.
  deferStack_.clear();
  inFunction_ = true;
  boxLocals_ = false;
  suspendPoints_.clear();
  asyncScratchBase_ = 0;
  asyncBodyStart_ = 0;

  // The child frame keeps the parent's state alive so nested closures can
  // resolve and re-export upvalues through it (see `resolveFromFrame`). A
  // deque keeps these addresses stable while more frames are pushed.
  FuncState saved;
  saved.bc = std::move(parent);
  saved.scopes = std::move(parentScopes);
  saved.loops = std::move(parentLoops);
  saved.deferStack = std::move(parentDeferStack);
  saved.nextReg = parentNextReg;
  saved.maxReg = parentMaxReg;
  saved.nextLocal = parentNextLocal;
  saved.maxLocal = parentMaxLocal;
  saved.line = parentLine;
  saved.col = parentCol;
  saved.inFunction = parentInFunction;
  saved.upvalueNames = std::move(parentUpvalueNames);
  saved.enclosing = funcStack_.empty() ? nullptr : &funcStack_.back();
  funcStack_.push_back(std::move(saved));

  // A body that can suspend boxes its locals and splits at every `await` or
  // `yield` (PHASE 11.2.3). A body with no suspension keeps the plain lowering,
  // so a simple `async fn` is unchanged. The flag is set before the parameters
  // are declared, so their `LocalVar` records the box.
  boxLocals_ = asyncBody && body && stmtContainsSuspension(*body);

  // The function body lives in the parameter scope; it is not a nested block.
  pushScope();
  for (const Param& param : params) {
    // A variadic parameter binds an array of the extra arguments, so its
    // annotation describes the elements and its binding type is `array`.
    TypeRef bindingType = param.variadic ? TypeRef{"array", false} : param.type;
    declareLocal(param.name, false, bindingType);
  }
  currentReturnType_ = returnType;
  currentIsAsync_ = isAsync;
  currentAsyncBody_ = asyncBody;
  currentOwnerClass_ = ownerClass;

  // Incoming arguments already sit in R0 .. R(n-1), so the prologue only has
  // to box each one into its cell. Afterwards the registers are reusable. A
  // suspending body boxes the parameter in a one-element array so a closure
  // created before an `await` keeps sharing the binding after it; `$frame` is
  // the step's own parameter and stays a plain value.
  for (size_t i = 0; i < params.size(); ++i) {
    if (boxLocals_ && params[i].name != "$frame") {
      const int savedNext = nextReg_;
      nextReg_ = bc_.numParams;  // temporaries must not clobber the arguments
      int box = emitBoxNew(static_cast<int>(i), line, col);
      emit(OpCode::DECLLOCAL, box, static_cast<int>(i));
      freeReg();
      nextReg_ = savedNext;
    } else {
      emit(OpCode::DECLLOCAL, static_cast<int>(i), static_cast<int>(i));
    }
  }
  maxReg_ = std::max(maxReg_, bc_.numParams);
  nextReg_ = 0;

  // Reserve the scratch window the splitter uses and jump over the body to the
  // resume dispatch, which is emitted once every suspension point is known.
  int dispatchJump = -1;
  if (boxLocals_) {
    asyncScratchBase_ = nextReg_;
    for (int i = 0; i < kAsyncScratchCount; ++i) allocReg();
    dispatchJump = emitJump(OpCode::JMP);
    asyncBodyStart_ = currentOffset();
  }

  if (!body) {
    fail("internal compiler error: function body is missing", line, col);
  }
  if (const auto* block = std::get_if<BlockStmt>(&body->node)) {
    compileBlockBody(*block);
  } else {
    compileStmt(*body);
  }

  // Falling off the end exits the function body's scope, so its deferred
  // blocks run before the implicit nil return (an explicit `return` already
  // emitted them on its own path).
  emitDeferredBlocks(1);

  // Falling off the end of a function returns nil, like the interpreter.
  int nilReg = allocReg();
  emit(OpCode::LOADK, nilReg, addConstant(Value()));
  if (currentAsyncBody_) nilReg = compileMakeStatus("done", nilReg, line, col);
  emit(OpCode::RETURN, nilReg);

  if (boxLocals_) {
    patchJump(dispatchJump, currentOffset());
    emitAsyncDispatch(line, col);
  }

  bc_.numRegisters = maxReg_;
  bc_.numLocals = maxLocal_;

  Bytecode proto = std::move(bc_);
  // The frame pushed for this child is finished; its `enclosing` pointer was
  // the previous top, so popping it leaves the parent frame valid.
  FuncState savedParent = std::move(funcStack_.back());
  funcStack_.pop_back();
  bc_ = std::move(savedParent.bc);
  currentUpvalueNames_ = std::move(savedParent.upvalueNames);
  nextReg_ = savedParent.nextReg;
  maxReg_ = savedParent.maxReg;
  nextLocal_ = savedParent.nextLocal;
  maxLocal_ = savedParent.maxLocal;
  scopes_ = std::move(savedParent.scopes);
  loops_ = std::move(savedParent.loops);
  deferStack_ = std::move(savedParent.deferStack);
  currentLine_ = savedParent.line;
  currentCol_ = savedParent.col;
  inFunction_ = savedParent.inFunction;
  currentReturnType_ = parentReturnType;
  currentIsAsync_ = parentIsAsync;
  currentAsyncBody_ = parentAsyncBody;
  boxLocals_ = parentBoxLocals;
  suspendPoints_ = std::move(parentSuspendPoints);
  asyncScratchBase_ = parentAsyncScratchBase;
  asyncBodyStart_ = parentAsyncBodyStart;
  currentOwnerClass_ = std::move(parentOwnerClass);

  int index = static_cast<int>(bc_.children.size());
  bc_.children.push_back(std::make_shared<Bytecode>(std::move(proto)));
  narrowing_ = std::move(parentNarrowing);
  return index;
}

int Compiler::compileAsyncFunctionValue(const std::string& name, const std::vector<Param>& params,
                                        const StmtPtr& body, int line, int col,
                                        const TypeRef& returnType, const std::string& ownerClass) {
  auto literal = [&](Value value) { return makeExpr(LiteralExpr{std::move(value)}, line, col); };
  auto variable = [&](const std::string& var) { return makeExpr(VariableExpr{var}, line, col); };
  auto entry = [](const std::string& key, ExprPtr value) {
    return MapEntry{key, nullptr, std::move(value)};
  };

  // The step function takes the task frame as its only parameter and binds the
  // declared parameters from `frame.args`. The rest of the body is unchanged,
  // so parameter access, closures and nested functions keep their normal
  // lowering.
  std::vector<StmtPtr> bodyStatements;
  for (size_t i = 0; i < params.size(); ++i) {
    const Param& param = params[i];
    ExprPtr args = makeExpr(IndexExpr{variable("$frame"), literal(Value("args"))}, line, col);
    ExprPtr value =
        makeExpr(IndexExpr{std::move(args), literal(Value(static_cast<int64_t>(i)))}, line, col);
    TypeRef type = param.variadic ? TypeRef{"array", false} : param.type;
    bodyStatements.push_back(makeStmt(
        LetStmt{param.name, type, std::move(value), Tok::Let, -1, DocComment{}}, line, col));
  }
  if (const auto* block = std::get_if<BlockStmt>(&body->node)) {
    for (const StmtPtr& statement : block->stmts) bodyStatements.push_back(statement);
  } else {
    bodyStatements.push_back(body);
  }
  StmtPtr stepBody = makeStmt(BlockStmt{std::move(bodyStatements)}, line, col);
  std::vector<Param> frameParam{Param{"$frame", TypeRef{}, false}};
  int stepChild = compileFunctionProto(name + "$step", frameParam, stepBody, line, col, returnType,
                                       ownerClass, false, true);

  int stepReg = allocReg();
  emit(OpCode::CLOSURE, stepReg, stepChild);
  int stepSlot = declareLocal("$asyncStep", false, TypeRef{"function", false});
  if (boxLocals_) {
    int box = emitBoxNew(stepReg, line, col);
    emit(OpCode::DECLLOCAL, box, stepSlot);
    freeReg();
  } else {
    emit(OpCode::DECLLOCAL, stepReg, stepSlot);
  }
  freeReg();

  // The factory is what the function name binds to. It builds the pending
  // future and the task frame and returns the future without running the body.
  std::vector<MapEntry> futureEntries;
  futureEntries.push_back(entry("$future", literal(Value(true))));
  futureEntries.push_back(entry("$state", literal(Value(std::string("pending")))));
  futureEntries.push_back(entry("$value", literal(Value())));
  futureEntries.push_back(entry("$error", literal(Value())));
  futureEntries.push_back(entry("$waiters", makeExpr(ArrayExpr{}, line, col)));
  futureEntries.push_back(entry("$handled", literal(Value(false))));

  std::vector<ExprPtr> args;
  for (const Param& param : params) args.push_back(variable(param.name));
  std::vector<MapEntry> taskEntries;
  taskEntries.push_back(entry("future", variable("$future")));
  taskEntries.push_back(entry("name", literal(Value(name))));
  taskEntries.push_back(entry("id", literal(Value(static_cast<int64_t>(0)))));
  taskEntries.push_back(entry("step", variable("$asyncStep")));
  taskEntries.push_back(entry("pc", literal(Value(static_cast<int64_t>(0)))));
  taskEntries.push_back(entry("args", makeExpr(ArrayExpr{std::move(args)}, line, col)));
  taskEntries.push_back(entry("regs", makeExpr(ArrayExpr{}, line, col)));
  taskEntries.push_back(entry("locals", makeExpr(ArrayExpr{}, line, col)));
  taskEntries.push_back(entry("done", literal(Value(false))));
  taskEntries.push_back(entry("enqueued", literal(Value(false))));
  taskEntries.push_back(entry("running", literal(Value(false))));
  taskEntries.push_back(entry("waiting", literal(Value(false))));

  std::vector<StmtPtr> factoryStatements;
  factoryStatements.push_back(
      makeStmt(LetStmt{"$future", TypeRef{}, makeExpr(MapExpr{std::move(futureEntries)}, line, col),
                       Tok::Let, -1, DocComment{}},
               line, col));
  factoryStatements.push_back(
      makeStmt(LetStmt{"$task", TypeRef{}, makeExpr(MapExpr{std::move(taskEntries)}, line, col),
                       Tok::Let, -1, DocComment{}},
               line, col));
  ExprPtr taskId =
      makeExpr(IndexExpr{variable("$task"), literal(Value(std::string("id")))}, line, col);
  factoryStatements.push_back(makeStmt(
      ExprStmt{makeExpr(
          AssignExpr{std::move(taskId), Tok::Eq, variable("__oskel_async_next_id"), line, col},
          line, col)},
      line, col));
  ExprPtr nextId = makeExpr(BinaryExpr{variable("__oskel_async_next_id"), Tok::Plus,
                                       literal(Value(static_cast<int64_t>(1))), line, col},
                            line, col);
  factoryStatements.push_back(makeStmt(
      ExprStmt{makeExpr(
          AssignExpr{variable("__oskel_async_next_id"), Tok::Eq, std::move(nextId), line, col},
          line, col)},
      line, col));
  ExprPtr trackTask =
      makeExpr(MemberExpr{variable("__oskel_async_tasks"), "push", false}, line, col);
  factoryStatements.push_back(
      makeStmt(ExprStmt{makeExpr(CallExpr{std::move(trackTask), {variable("$task")}}, line, col)},
               line, col));
  ExprPtr target =
      makeExpr(IndexExpr{variable("$future"), literal(Value(std::string("$task")))}, line, col);
  factoryStatements.push_back(makeStmt(
      ExprStmt{makeExpr(AssignExpr{std::move(target), Tok::Eq, variable("$task"), line, col}, line,
                        col)},
      line, col));
  // `future.cancel()` (PHASE 11.2.5b): the bound closure lives in the map, so
  // the method form needs no static type and no backend support.
  ExprPtr cancelSlot = makeExpr(
      IndexExpr{variable("$future"), literal(Value(std::string(kAsyncCancelName)))}, line, col);
  ExprPtr cancelClosure =
      makeExpr(CallExpr{variable("__oskel_async_future_cancel"), {variable("$future")}}, line, col);
  factoryStatements.push_back(
      makeStmt(ExprStmt{makeExpr(
                   AssignExpr{std::move(cancelSlot), Tok::Eq, std::move(cancelClosure), line, col},
                   line, col)},
               line, col));
  // `future.then(cb)` / `future.catch(cb)` use the same stored-closure shape.
  for (const char* method : {kAsyncThenName, kAsyncCatchName}) {
    ExprPtr slot =
        makeExpr(IndexExpr{variable("$future"), literal(Value(std::string(method)))}, line, col);
    ExprPtr closure = makeExpr(
        CallExpr{variable(std::string("__oskel_async_future_") + method), {variable("$future")}},
        line, col);
    factoryStatements.push_back(makeStmt(
        ExprStmt{makeExpr(AssignExpr{std::move(slot), Tok::Eq, std::move(closure), line, col}, line,
                          col)},
        line, col));
  }
  ExprPtr setClass = makeExpr(CallExpr{variable("$setClass"),
                                       {variable("$future"), literal(Value(std::string("Future"))),
                                        makeExpr(MapExpr{}, line, col)}},
                              line, col);
  factoryStatements.push_back(makeStmt(ExprStmt{std::move(setClass)}, line, col));
  ExprPtr spawnCall = makeExpr(CallExpr{variable(kAsyncSpawn), {variable("$future")}}, line, col);
  factoryStatements.push_back(makeStmt(ExprStmt{std::move(spawnCall)}, line, col));
  factoryStatements.push_back(makeStmt(ReturnStmt{variable("$future")}, line, col));
  StmtPtr factoryBody = makeStmt(BlockStmt{std::move(factoryStatements)}, line, col);
  int factoryChild = compileFunctionProto(name, params, factoryBody, line, col,
                                          TypeRef{"Future", false}, ownerClass, false, false);

  int factoryReg = allocReg();
  emit(OpCode::CLOSURE, factoryReg, factoryChild);
  return factoryReg;
}

int Compiler::compileLambda(const LambdaExpr& lambda, int line, int col) {
  // A lambda is an anonymous function value: compile its body as a child proto
  // and instantiate it with CLOSURE, exactly like a named declaration but
  // without binding a name anywhere. A lambda the parser synthesized for a
  // `class` method carries a name (for diagnostics) and its declared return
  // type (so the body is checked like a named `fn`); a user lambda leaves both
  // empty.
  currentLine_ = line;
  currentCol_ = col;
  // A lambda written inside a method body captures that method's `self`, so it
  // inherits the owner class and its field writes are checked too. A lambda the
  // parser synthesized for a class method carries the class itself. The value is
  // copied: `compileFunctionProto` moves `currentOwnerClass_` into its saved
  // frame, which would dangle a reference into it.
  const std::string owner = lambda.ownerClass.empty() ? currentOwnerClass_ : lambda.ownerClass;
  const std::string name = lambda.name.empty() ? "<anonymous>" : lambda.name;
  // A lambda infers its parameter types from its context -- a call argument's
  // callback, or the annotation on the binding it is assigned to -- and is
  // dynamic when there is none, so a lambda is never rejected here. Only a named
  // `fn` must spell out every type (see `requireAnnotations`). The parser
  // synthesizes a lambda per class method (whose signature the class
  // declaration already validates), and the grammar has no `: ret` position, so
  // the return type comes from the body.
  if (lambda.isAsync) {
    return compileAsyncFunctionValue(name, lambda.params, lambda.body, line, col, lambda.returnType,
                                     owner);
  }
  int child = compileFunctionProto(name, lambda.params, lambda.body, line, col, lambda.returnType,
                                   owner, false);
  int reg = allocReg();
  emit(OpCode::CLOSURE, reg, child);
  return reg;
}

void Compiler::narrowTo(NarrowingState& state, const Expr& target, const TypeRef& type) const {
  if (!type.isPresent()) return;
  const auto* variable = std::get_if<VariableExpr>(&target.node);
  if (variable == nullptr) return;
  LocalVar local;
  if (resolveLocal(variable->name, local)) {
    state.locals[local.slot] = type;
    return;
  }
  // An upvalue is not typed by `inferExprType`, so a narrowing on it would be
  // invisible; skip it rather than record a global entry that names a local of
  // an enclosing frame.
  if (currentUpvalueNames_.count(variable->name) != 0) return;
  state.globals[variable->name] = type;
}

TypeRef Compiler::narrowedTypeOf(const Expr& target, const NarrowingState& state) const {
  const auto* variable = std::get_if<VariableExpr>(&target.node);
  if (variable != nullptr) {
    LocalVar local;
    if (resolveLocal(variable->name, local)) {
      auto narrowed = state.locals.find(local.slot);
      if (narrowed != state.locals.end()) return narrowed->second;
    } else {
      auto narrowed = state.globals.find(variable->name);
      if (narrowed != state.globals.end()) return narrowed->second;
    }
  }
  return inferExprType(target);
}

TypeRef Compiler::withoutNullability(const Expr& target, const NarrowingState& state) const {
  TypeRef type = narrowedTypeOf(target, state);
  if (!type.isPresent()) return TypeRef{};
  type.nullable = false;
  return type;
}

TypeRef Compiler::complementFor(const Expr& target, const std::string& member,
                                const NarrowingState& state) const {
  TypeRef current = narrowedTypeOf(target, state);
  if (!current.isPresent() || current.name == "any") return TypeRef{};
  if (current.isUnion()) {
    TypeRef result;
    bool any = false;
    for (const std::string& alternative : current.members()) {
      if (alternative == member) continue;
      if (!any) {
        result.name = alternative;
        any = true;
      } else if (alternative != result.name) {
        result.alternatives.push_back(alternative);
      }
    }
    if (!any) return TypeRef{};
    result.nullable = current.nullable && member != "nil";
    return result;
  }
  if (current.name == member) {
    // The only member is gone; all that can remain is `nil`.
    if (current.nullable && member != "nil") return TypeRef{"nil", false};
    return TypeRef{};
  }
  // Removing a member the type never had leaves it unchanged, and the declared
  // type already says so.
  return TypeRef{};
}

void Compiler::collectNarrowing(const Expr& condition, bool positive, NarrowingState& state) const {
  if (const auto* unary = std::get_if<UnaryExpr>(&condition.node)) {
    if (unary->op == Tok::Bang) {
      collectNarrowing(*unary->operand, !positive, state);
      return;
    }
  }
  if (const auto* binary = std::get_if<BinaryExpr>(&condition.node)) {
    if (binary->op == Tok::AmpAmp) {
      // A true conjunction proves both sides; a false one proves neither, since
      // either operand may have failed.
      if (positive) {
        collectNarrowing(*binary->lhs, true, state);
        collectNarrowing(*binary->rhs, true, state);
      }
      return;
    }
    if (binary->op == Tok::PipePipe) {
      // Only a false disjunction proves both sides false.
      if (!positive) {
        collectNarrowing(*binary->lhs, false, state);
        collectNarrowing(*binary->rhs, false, state);
      }
      return;
    }
    if (binary->op == Tok::EqEq || binary->op == Tok::BangEq) {
      const bool equal = binary->op == Tok::EqEq;
      const bool matches = positive == equal;

      // `type(x) == "T"` / `"T" == type(x)`. The call is only the builtin when
      // the name is not shadowed by a binding.
      LocalVar local;
      const bool typeIsBuiltin = !resolveLocal("type", local) &&
                                 currentUpvalueNames_.count("type") == 0 &&
                                 declaredGlobals_.count("type") == 0;
      const Expr* subject = nullptr;
      std::string member;
      if (typeIsBuiltin) {
        auto typeSubject = [&](const Expr& callExpr, const Expr& value) -> const Expr* {
          const auto* call = std::get_if<CallExpr>(&callExpr.node);
          if (call == nullptr || call->args.size() != 1) return nullptr;
          const auto* callee = std::get_if<VariableExpr>(&call->callee->node);
          if (callee == nullptr || callee->name != "type") return nullptr;
          const auto* literal = std::get_if<LiteralExpr>(&value.node);
          if (literal == nullptr || !literal->value.isStr()) return nullptr;
          member = literal->value.asStr();
          return call->args[0].get();
        };
        subject = typeSubject(*binary->lhs, *binary->rhs);
        if (subject == nullptr) subject = typeSubject(*binary->rhs, *binary->lhs);
      }
      if (subject != nullptr) {
        if (matches) {
          narrowTo(state, *subject, TypeRef{member, false});
        } else {
          TypeRef rest = complementFor(*subject, member, state);
          if (rest.isPresent()) narrowTo(state, *subject, rest);
        }
        return;
      }

      // `x == nil` / `x != nil`: the false branch of one is the true branch of
      // the other, so both spellings narrow the same way.
      const Expr* nilSubject = nullptr;
      if (isNilLiteral(*binary->rhs) && std::get_if<VariableExpr>(&binary->lhs->node) != nullptr) {
        nilSubject = binary->lhs.get();
      } else if (isNilLiteral(*binary->lhs) &&
                 std::get_if<VariableExpr>(&binary->rhs->node) != nullptr) {
        nilSubject = binary->rhs.get();
      }
      if (nilSubject != nullptr) {
        if (matches) {
          narrowTo(state, *nilSubject, TypeRef{"nil", false});
        } else {
          TypeRef rest = withoutNullability(*nilSubject, state);
          if (rest.isPresent()) narrowTo(state, *nilSubject, rest);
        }
      }
      return;
    }
    return;
  }
  if (const auto* call = std::get_if<CallExpr>(&condition.node)) {
    if (call->args.size() != 1) return;
    const auto* callee = std::get_if<VariableExpr>(&call->callee->node);
    if (callee == nullptr || callee->name != "isError") return;
    LocalVar local;
    if (resolveLocal("isError", local) || currentUpvalueNames_.count("isError") != 0 ||
        declaredGlobals_.count("isError") != 0) {
      return;
    }
    const Expr& subject = *call->args[0];
    if (positive) {
      narrowTo(state, subject, TypeRef{"error", false});
    } else {
      TypeRef rest = complementFor(subject, "error", state);
      if (rest.isPresent()) narrowTo(state, subject, rest);
    }
  }
}

void Compiler::compileIf(const IfStmt& s) {
  int condition = compileExpr(*s.condition);
  int elseJump = emitJump(OpCode::JMP_IF_FALSE, condition);
  freeReg();

  // The condition is compiled, so an upvalue it mentioned is now known and
  // `collectNarrowing` will not mistake it for a global. Each branch gets its
  // own copy of the narrowing in force; a nested `else if` starts from the
  // negation of the outer condition.
  const NarrowingState saved = narrowing_;
  NarrowingState thenState = narrowing_;
  collectNarrowing(*s.condition, true, thenState);
  NarrowingState elseState = narrowing_;
  collectNarrowing(*s.condition, false, elseState);

  // The `then` branch always creates a scope, like `execBlock(..., true)`.
  narrowing_ = std::move(thenState);
  compileScopedBlock(*s.thenBranch);
  // A `then` branch that cannot fall through means reaching the statement after
  // the `if` proves the condition false, so the negation stays in force there.
  const bool thenExits = stmtAlwaysExits(*s.thenBranch);

  if (s.elseBranch) {
    int endJump = emitJump(OpCode::JMP);
    patchJump(elseJump, currentOffset());
    // `else { ... }` creates a scope because it is a BlockStmt; `else if` is
    // compiled in the current scope, exactly like `exec` in the interpreter.
    narrowing_ = std::move(elseState);
    compileStmt(*s.elseBranch);
    patchJump(endJump, currentOffset());
    narrowing_ = saved;
  } else {
    patchJump(elseJump, currentOffset());
    narrowing_ = thenExits ? std::move(elseState) : saved;
  }
}

// ------------------------------------------------------- the implicit arena mark
//
// A loop is the shape the arena cannot bound on its own: the frame rewind
// (`protoReleasesArena`, PHASE 14.1) fires once, when the frame returns, and a
// streaming loop usually stores into a container declared outside it -- exactly
// the escape that rule refuses -- so an iteration's temporaries pile up until
// the function ends. The explicit pair (`arenaMark`/`arenaRelease`, item 49)
// solves it, but asking the programmer to write it puts a memory detail in the
// source of every hot loop. This pass adds it: when an iteration provably keeps
// its allocations to itself, the compiler emits the same pair itself.
//
// The rule is a fail-closed whitelist. `arenaStmtIsClean`/`arenaExprIsClean`
// accept only the node kinds whose evaluation cannot move an arena value out of
// the iteration -- a call to a builtin that keeps no argument, a closure, a
// `defer`, a `try` and an `async` form are all refused -- and an assignment is
// accepted only when its value is provably a scalar (`arenaShapeOf`), because
// `last = str(x)` would hand out text the release is about to free. A node kind
// the walk does not list refuses the mark, so a language addition is safe by
// default instead of silently mis-compiled.
namespace {

bool isScalarTypeName(const std::string& name) {
  return name == "int" || name == "double" || name == "float" || name == "bool" || name == "nil";
}

// Builtins whose *result* is a scalar whatever the arguments are, so assigning
// one to a variable declared outside the loop hands nothing into the arena.
// `str`, `repr`, `chr`, `type` and `input` answer a string and are deliberately
// absent.
bool scalarResultBuiltin(const std::string& name) {
  static const char* const kNames[] = {"len",  "ord",   "int",  "double", "bool", "isError",
                                       "abs",  "min",   "max",  "floor",  "ceil", "round",
                                       "sqrt", "clock", "time", "random", "seed", "memSize"};
  for (const char* candidate : kNames) {
    if (name == candidate) return true;
  }
  return false;
}

bool isComparisonOrLogical(Tok op) {
  return op == Tok::EqEq || op == Tok::BangEq || op == Tok::Lt || op == Tok::LtEq ||
         op == Tok::Gt || op == Tok::GtEq || op == Tok::AmpAmp || op == Tok::PipePipe;
}

}  // namespace

Compiler::ArenaShape Compiler::arenaShapeOf(const Expr& expr) const {
  if (const auto* literal = std::get_if<LiteralExpr>(&expr.node)) {
    return isScalarTypeName(literal->value.typeName()) ? ArenaShape::Scalar : ArenaShape::Arena;
  }
  if (const auto* variable = std::get_if<VariableExpr>(&expr.node)) {
    LocalVar local;
    if (resolveLocal(variable->name, local)) {
      const TypeRef& type = local.type;
      if (type.isPresent() && !type.isUnion() && isScalarTypeName(type.name)) {
        return ArenaShape::Scalar;
      }
      return ArenaShape::Unknown;
    }
    // A top-level `var total = 0` is typed by `declareGlobalType`, so a loop at
    // the top level reads the same answer a loop in a function gets.
    TypeRef global;
    if (lookupGlobalType(variable->name, global) && global.isPresent() && !global.isUnion() &&
        isScalarTypeName(global.name)) {
      return ArenaShape::Scalar;
    }
    return ArenaShape::Unknown;
  }
  if (const auto* unary = std::get_if<UnaryExpr>(&expr.node)) {
    return arenaShapeOf(*unary->operand) == ArenaShape::Scalar ? ArenaShape::Scalar
                                                               : ArenaShape::Unknown;
  }
  if (const auto* binary = std::get_if<BinaryExpr>(&expr.node)) {
    // A comparison or a logical operator answers a bool from any two operands.
    if (isComparisonOrLogical(binary->op)) return ArenaShape::Scalar;
    // Arithmetic is scalar only when both sides are: `+` on either a string or
    // an unknown operand builds a string, which lives in the arena.
    if (arenaShapeOf(*binary->lhs) == ArenaShape::Scalar &&
        arenaShapeOf(*binary->rhs) == ArenaShape::Scalar) {
      return ArenaShape::Scalar;
    }
    return ArenaShape::Unknown;
  }
  if (const auto* ternary = std::get_if<TernaryExpr>(&expr.node)) {
    // Only the branches' shape matters: the condition is read, never stored.
    return arenaShapeOf(*ternary->thenExpr) == ArenaShape::Scalar &&
                   arenaShapeOf(*ternary->elseExpr) == ArenaShape::Scalar
               ? ArenaShape::Scalar
               : ArenaShape::Unknown;
  }
  if (const auto* assign = std::get_if<AssignExpr>(&expr.node)) {
    // An assignment answers the value it stored, so `s = s + i * 2` is scalar
    // when both sides are. Without this case the shape was unknown, which set
    // `arenaAllocates_` and gave every loop with a plain assignment an arena
    // pair -- `arith` paid a rewind call per iteration for garbage that did
    // not exist. A compound operator combines the target and the value, so a
    // `s += 1` on a string stays unknown; `++`/`--` answer the target.
    if (assign->value == nullptr) return arenaShapeOf(*assign->target);
    if (assign->op == Tok::Eq) return arenaShapeOf(*assign->value);
    return arenaShapeOf(*assign->target) == ArenaShape::Scalar &&
                   arenaShapeOf(*assign->value) == ArenaShape::Scalar
               ? ArenaShape::Scalar
               : ArenaShape::Unknown;
  }
  if (const auto* assertion = std::get_if<NonNullExpr>(&expr.node)) {
    return arenaShapeOf(*assertion->operand);
  }
  if (const auto* call = std::get_if<CallExpr>(&expr.node)) {
    if (const auto* callee = std::get_if<VariableExpr>(&call->callee->node)) {
      LocalVar local;
      // A local, a global the program declared or a class of the same name is
      // not the builtin, so its result is not known here.
      if (!resolveLocal(callee->name, local) && userGlobals_.count(callee->name) == 0 &&
          scalarResultBuiltin(callee->name)) {
        return ArenaShape::Scalar;
      }
    }
    return ArenaShape::Unknown;
  }
  return ArenaShape::Unknown;
}

bool Compiler::arenaExprIsClean(const Expr& expr) const {
  // Anything whose value is not provably a scalar may build a string, an array
  // or a map, which is what makes the pair worth its two instructions.
  if (arenaShapeOf(expr) != ArenaShape::Scalar) arenaAllocates_ = true;
  return std::visit(
      [&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, LiteralExpr> || std::is_same_v<T, VariableExpr>) {
          return true;
        } else if constexpr (std::is_same_v<T, InterpExpr>) {
          for (const InterpPart& part : node.parts) {
            if (part.isText()) continue;
            if (part.expr() == nullptr || !arenaExprIsClean(*part.expr())) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, ArrayExpr>) {
          for (const ExprPtr& element : node.elements) {
            if (element == nullptr || !arenaExprIsClean(*element)) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, MapExpr>) {
          for (const MapEntry& entry : node.entries) {
            if (entry.keyExpr != nullptr && !arenaExprIsClean(*entry.keyExpr)) return false;
            if (entry.value == nullptr || !arenaExprIsClean(*entry.value)) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, StructLitExpr>) {
          for (const StructLitEntry& entry : node.entries) {
            if (entry.value == nullptr || !arenaExprIsClean(*entry.value)) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, UnaryExpr>) {
          return node.operand != nullptr && arenaExprIsClean(*node.operand);
        } else if constexpr (std::is_same_v<T, BinaryExpr>) {
          return node.lhs != nullptr && node.rhs != nullptr && arenaExprIsClean(*node.lhs) &&
                 arenaExprIsClean(*node.rhs);
        } else if constexpr (std::is_same_v<T, AssignExpr>) {
          // Only a plain variable may be assigned, and only a scalar. A write
          // into a container is refused whatever the value is: the container's
          // *storage* lives in the arena, so `out[len(out)] = 0` on an array
          // declared outside the loop can reallocate the element block above the
          // mark while `out` still points at it -- the release then frees the
          // array the next turn writes through. The key has the same problem
          // (`m["k${i}"] = v` stores the built key), and a field write is a
          // container write too. Both were real mis-compiles before this rule.
          if (node.target == nullptr || std::get_if<VariableExpr>(&node.target->node) == nullptr) {
            return false;
          }
          if (node.value != nullptr && arenaShapeOf(*node.value) != ArenaShape::Scalar) {
            return false;
          }
          return arenaExprIsClean(*node.target) &&
                 (node.value == nullptr || arenaExprIsClean(*node.value));
        } else if constexpr (std::is_same_v<T, TernaryExpr>) {
          return node.condition != nullptr && node.thenExpr != nullptr &&
                 node.elseExpr != nullptr && arenaExprIsClean(*node.condition) &&
                 arenaExprIsClean(*node.thenExpr) && arenaExprIsClean(*node.elseExpr);
        } else if constexpr (std::is_same_v<T, CallExpr>) {
          // Only a direct call of a builtin that keeps no argument: a method
          // (`xs.push(i)`) stores the value, and user code may do anything.
          const auto* callee = std::get_if<VariableExpr>(&node.callee->node);
          if (callee == nullptr || !builtinKeepsNoArguments(callee->name)) return false;
          LocalVar local;
          if (resolveLocal(callee->name, local) || userGlobals_.count(callee->name) != 0) {
            return false;
          }
          for (const ExprPtr& arg : node.args) {
            if (arg == nullptr || !arenaExprIsClean(*arg)) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, IndexExpr>) {
          return node.object != nullptr && node.index != nullptr &&
                 arenaExprIsClean(*node.object) && arenaExprIsClean(*node.index);
        } else if constexpr (std::is_same_v<T, SliceExpr>) {
          return node.object != nullptr && arenaExprIsClean(*node.object) &&
                 (node.start == nullptr || arenaExprIsClean(*node.start)) &&
                 (node.end == nullptr || arenaExprIsClean(*node.end)) &&
                 (node.step == nullptr || arenaExprIsClean(*node.step));
        } else if constexpr (std::is_same_v<T, MemberExpr>) {
          return node.object != nullptr && arenaExprIsClean(*node.object);
        } else if constexpr (std::is_same_v<T, NonNullExpr>) {
          return node.operand != nullptr && arenaExprIsClean(*node.operand);
        } else if constexpr (std::is_same_v<T, RangeExpr>) {
          return node.start != nullptr && node.end != nullptr && arenaExprIsClean(*node.start) &&
                 arenaExprIsClean(*node.end);
        } else {
          // `LambdaExpr`, `AwaitExpr`, `SpawnExpr`, `YieldExpr`, `TryExpr`,
          // `CatchExpr` and anything added later: refuse the mark.
          return false;
        }
      },
      expr.node);
}

bool Compiler::arenaStmtIsClean(const Stmt& stmt) const {
  return std::visit(
      [&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ExprStmt>) {
          return node.expr != nullptr && arenaExprIsClean(*node.expr);
        } else if constexpr (std::is_same_v<T, LetStmt>) {
          return node.init == nullptr || arenaExprIsClean(*node.init);
        } else if constexpr (std::is_same_v<T, BlockStmt>) {
          for (const StmtPtr& inner : node.stmts) {
            if (inner == nullptr || !arenaStmtIsClean(*inner)) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, IfStmt>) {
          return node.condition != nullptr && arenaExprIsClean(*node.condition) &&
                 node.thenBranch != nullptr && arenaStmtIsClean(*node.thenBranch) &&
                 (node.elseBranch == nullptr || arenaStmtIsClean(*node.elseBranch));
        } else if constexpr (std::is_same_v<T, WhileStmt>) {
          return node.condition != nullptr && arenaExprIsClean(*node.condition) &&
                 node.body != nullptr && arenaStmtIsClean(*node.body);
        } else if constexpr (std::is_same_v<T, DoWhileStmt>) {
          return node.condition != nullptr && arenaExprIsClean(*node.condition) &&
                 node.body != nullptr && arenaStmtIsClean(*node.body);
        } else if constexpr (std::is_same_v<T, ForStmt>) {
          // `init` runs before the mark, so only the condition, the step and the
          // body are inside the region.
          return (node.condition == nullptr || arenaExprIsClean(*node.condition)) &&
                 (node.step == nullptr || arenaExprIsClean(*node.step)) && node.body != nullptr &&
                 arenaStmtIsClean(*node.body);
        } else if constexpr (std::is_same_v<T, ForInStmt>) {
          // The iterable is evaluated before the mark; `ITER` gives the body a
          // value the loop variable is re-declared with each turn, so the body
          // is the only part that must stay inside.
          return node.body != nullptr && arenaStmtIsClean(*node.body);
        } else if constexpr (std::is_same_v<T, SwitchStmt>) {
          if (node.subject == nullptr || !arenaExprIsClean(*node.subject)) return false;
          for (const SwitchCase& entry : node.cases) {
            for (const ExprPtr& value : entry.values) {
              if (value == nullptr || !arenaExprIsClean(*value)) return false;
            }
            if (entry.body != nullptr && !arenaStmtIsClean(*entry.body)) return false;
          }
          return node.defaultBody == nullptr || arenaStmtIsClean(*node.defaultBody);
        } else if constexpr (std::is_same_v<T, MatchStmt>) {
          if (node.subject == nullptr || !arenaExprIsClean(*node.subject)) return false;
          for (const MatchArm& arm : node.arms) {
            if (arm.guard != nullptr && !arenaExprIsClean(*arm.guard)) return false;
            if (arm.body != nullptr && !arenaStmtIsClean(*arm.body)) return false;
          }
          return node.defaultBody == nullptr || arenaStmtIsClean(*node.defaultBody);
        } else if constexpr (std::is_same_v<T, ReturnStmt>) {
          // A `return` leaves the region without running the release, so a
          // returned arena value stays alive with the frame that owns it.
          return node.value == nullptr || arenaExprIsClean(*node.value);
        } else if constexpr (std::is_same_v<T, BreakStmt> || std::is_same_v<T, ContinueStmt>) {
          return true;
        } else {
          // `defer`, a declaration, an import, an `extern` block, and anything
          // added later: refuse the mark.
          return false;
        }
      },
      stmt.node);
}

bool Compiler::arenaLoopIsEligible(const Stmt& body,
                                   std::initializer_list<const Expr*> inside) const {
  // An async frame boxes its locals in the arena itself, and the state machine
  // resumes through those boxes: a release would free the state it is about to
  // read.
  if (boxLocals_) return false;
  arenaAllocates_ = false;
  for (const Expr* expr : inside) {
    if (expr != nullptr && !arenaExprIsClean(*expr)) return false;
  }
  if (!arenaStmtIsClean(body)) return false;
  // A loop that provably allocates nothing gains nothing from the pair, and two
  // instructions per turn in the interpreter's hot path is a worse trade than
  // the memory they would save: `(acc + i) % 1000` must stay untouched.
  return arenaAllocates_;
}

int Compiler::beginArenaScope() {
  // The mark lives in a frame local of its own: a register would not survive
  // the body, and a `$`-prefixed name cannot collide with a source identifier
  // (the lexer has no such token).
  int slot = declareLocal("$arena" + std::to_string(++arenaScopes_), false);
  int reg = allocReg();
  emit(OpCode::ARENA_MARK, reg);
  emit(OpCode::DECLLOCAL, reg, slot);
  freeReg();
  return slot;
}

void Compiler::endArenaScope(int markSlot) {
  if (markSlot < 0) return;
  int reg = allocReg();
  emit(OpCode::GETLOCAL, reg, markSlot);
  emit(OpCode::ARENA_RELEASE, reg);
  freeReg();
}

void Compiler::compileWhile(const WhileStmt& s) {
  // The implicit arena mark (see `arenaLoopIsEligible`): the condition runs
  // inside the region, so it must be as clean as the body.
  int mark = arenaLoopIsEligible(*s.body, {s.condition.get()}) ? beginArenaScope() : -1;
  int loopStart = currentOffset();
  int condition = compileExpr(*s.condition);
  int exitJump = emitJump(OpCode::JMP_IF_FALSE, condition);
  freeReg();

  // The condition holds on entry to the body, so `while (x != nil) { ... }`
  // narrows `x` exactly as `if (x != nil) { ... }` does. The saved state is
  // restored after the loop: a `break` leaves with the condition still true, so
  // the negation cannot be assumed there.
  const NarrowingState savedNarrowing = narrowing_;
  collectNarrowing(*s.condition, true, narrowing_);

  // `while` has no scope of its own; the body's scope (pushed by
  // `compileScopedBlock`) is one deeper. A `break`/`continue` unwinds down to
  // it, so a `defer` in the body runs even when the loop is left early.
  LoopScope loopScope(loops_, scopes_.size() + 1, s.label);
  compileScopedBlock(*s.body);
  Loop loop = loopScope.finish();
  narrowing_ = savedNarrowing;

  endArenaScope(mark);  // the iteration's temporaries, unless a `continue` jumped over it
  int backJump = emitJump(OpCode::JMP);
  patchJump(backJump, loopStart);

  int after = currentOffset();
  patchJump(exitJump, after);
  for (int index : loop.breaks) patchJump(index, after);
  for (int index : loop.continues) patchJump(index, loopStart);  // re-evaluates the condition
  endArenaScope(mark);  // the final condition's temporaries, and a `break`'s
}

// `do { body } while (cond);` (PHASE 6.5). The body runs first, so its scope is
// entered before the condition is compiled. `continue` jumps to the condition
// test (not the top of the body), and `break` leaves the loop.
void Compiler::compileDoWhile(const DoWhileStmt& s) {
  int mark = arenaLoopIsEligible(*s.body, {s.condition.get()}) ? beginArenaScope() : -1;
  int loopStart = currentOffset();

  // The body is a block whose scope is one deeper than the loop's; a
  // `break`/`continue` unwinds down to it so a `defer` in the body runs.
  LoopScope loopScope(loops_, scopes_.size() + 1, s.label);
  compileScopedBlock(*s.body);
  Loop loop = loopScope.finish();

  // The condition is tested after every iteration; `continue` re-tests it.
  // Nothing is narrowed here: the first pass runs before the test, so the body
  // cannot assume the condition holds.
  // The release sits before that target, so a `continue` skips it -- the
  // conservative direction.
  endArenaScope(mark);
  int conditionStart = currentOffset();
  int condition = compileExpr(*s.condition);
  freeReg();
  int backJump = emitJump(OpCode::JMP_IF_TRUE, condition);
  patchJump(backJump, loopStart);

  int after = currentOffset();
  for (int index : loop.breaks) patchJump(index, after);
  for (int index : loop.continues) patchJump(index, conditionStart);
  endArenaScope(mark);
}

void Compiler::compileFor(const ForStmt& s) {
  // `for` creates its own scope for the initializer; the body creates another.
  pushScope();
  if (s.init) compileStmt(*s.init);

  // The mark comes after `init`: `for (var s = ...; ...)` must keep its
  // initializer across the iterations, and an assignment of an arena value to
  // that variable is refused by the analysis, so the step cannot hand one in
  // either.
  int mark =
      arenaLoopIsEligible(*s.body, {s.condition.get(), s.step.get()}) ? beginArenaScope() : -1;
  int loopStart = currentOffset();
  int exitJump = -1;
  const NarrowingState savedNarrowing = narrowing_;
  if (s.condition) {
    int condition = compileExpr(*s.condition);
    exitJump = emitJump(OpCode::JMP_IF_FALSE, condition);
    freeReg();
    // The condition holds on entry to the body, like `while`'s.
    collectNarrowing(*s.condition, true, narrowing_);
  }

  // Unwind down to the body's scope (one deeper than the `for` scope) so a
  // `defer` in the body runs on `break`/`continue`.
  LoopScope loopScope(loops_, scopes_.size() + 1, s.label);
  compileScopedBlock(*s.body);
  Loop loop = loopScope.finish();
  narrowing_ = savedNarrowing;

  // `continue` jumps to the step, not to the condition, so the release is
  // emitted at the step's own offset: both paths run it.
  int stepStart = currentOffset();
  endArenaScope(mark);
  if (s.step) {
    compileExpr(*s.step);
    freeReg();
  }

  int backJump = emitJump(OpCode::JMP);
  patchJump(backJump, loopStart);

  int after = currentOffset();
  if (exitJump >= 0) patchJump(exitJump, after);
  for (int index : loop.breaks) patchJump(index, after);
  for (int index : loop.continues) patchJump(index, stepStart);
  endArenaScope(mark);

  popScope();
}

void Compiler::compileForIn(const ForInStmt& s) {
  checkFutureAccess(*s.iterable, s.iterable->line, s.iterable->col);
  // Evaluate the iterable once. The cursor starts as nil, which tells ITER to
  // initialize it from the iterable on the first call (0 for arrays, strings
  // and maps; the start bound for ranges).
  int iterable = compileExpr(*s.iterable);
  int cursor = allocReg();
  emit(OpCode::LOADK, cursor, addConstant(Value()));
  int item = allocReg();
  int done = allocReg();
  // The value variable of `for k, v in map` reads the paired value straight
  // from `ITER` (operand `d`), so the loop body holds no per-iteration call.
  // The register is only reserved when the loop has a value variable.
  int value = s.valueVar.empty() ? -1 : allocReg();

  // The iterable and the four loop registers are established before the mark,
  // so the release can never free them: they are allocated below the region.
  int mark = arenaLoopIsEligible(*s.body, {}) ? beginArenaScope() : -1;
  int loopStart = currentOffset();
  int iterIndex = emit(OpCode::ITER, item, iterable, cursor);
  // ITER takes four register operands: the item (a), the iterable (b), the
  // cursor (c), the paired value (d, -1 when the loop has no value variable)
  // and the done flag (e). `jump` is not used: ITER is not a jump instruction.
  bc_.code[static_cast<size_t>(iterIndex)].d = value;
  bc_.code[static_cast<size_t>(iterIndex)].e = done;

  int exitJump = emitJump(OpCode::JMP_IF_TRUE, done);
  // Each turn gets a fresh cell for the loop variable, so closures created in
  // the body capture the value of their own iteration (interpreter parity).
  pushScope();
  // The loop variable takes the iterable's element type when it is known: an
  // `int` from a range, the character of a `string`, the key of a `map` and the
  // argument of an `array<T>`. A `match` on the variable then has a subject
  // type to check exhaustiveness against.
  TypeRef itemType;
  if (std::holds_alternative<RangeExpr>(s.iterable->node)) {
    itemType = TypeRef{"int"};
  } else {
    const TypeRef iterableType = inferExprType(*s.iterable);
    if (iterableType.isPresent() && !iterableType.isUnion()) {
      if (iterableType.name == "string" || iterableType.name == "map") {
        itemType = TypeRef{"string"};
      } else if (iterableType.name == "array" && !iterableType.typeArgs.empty()) {
        itemType = iterableType.typeArgs.front();
      }
    }
  }
  int slot = declareLocal(s.var, false, itemType);
  if (boxLocals_) {
    int box = emitBoxNew(item, currentLine_, currentCol_);
    emit(OpCode::DECLLOCAL, box, slot);
    freeReg();
  } else {
    emit(OpCode::DECLLOCAL, item, slot);
  }

  // `for k, v in map`: the second variable holds the value that ITER produced
  // alongside the key (a non-map iterable makes ITER raise with a message that
  // points at the loop).
  if (!s.valueVar.empty()) {
    int valueSlot = declareLocal(s.valueVar, false);
    if (boxLocals_) {
      int box = emitBoxNew(value, currentLine_, currentCol_);
      emit(OpCode::DECLLOCAL, box, valueSlot);
      freeReg();
    } else {
      emit(OpCode::DECLLOCAL, value, valueSlot);
    }
  }

  // `for-in` compiles the body inline in the loop-variable scope, so that
  // scope (the current one) is the depth `break`/`continue` unwind to.
  LoopScope loopScope(loops_, scopes_.size(), s.label);
  if (const auto* block = std::get_if<BlockStmt>(&s.body->node)) {
    compileBlockBody(*block);
  } else {
    compileStmt(*s.body);
  }
  // End of a normal iteration: the body's deferred blocks run before looping.
  emitDeferredBlocks(scopes_.size());
  Loop loop = loopScope.finish();

  endArenaScope(mark);
  int backJump = emitJump(OpCode::JMP);
  patchJump(backJump, loopStart);

  int after = currentOffset();
  patchJump(exitJump, after);
  for (int index : loop.breaks) patchJump(index, after);
  for (int index : loop.continues) patchJump(index, loopStart);
  endArenaScope(mark);

  popScope();
  freeReg(nextReg_ - iterable);
}

void Compiler::compileSwitch(const SwitchStmt& s) {
  // The subject is evaluated exactly once and kept in a register for the whole
  // switch. Every case label is compared against it: equality for a literal,
  // membership (`IN`) for a range. There is no fallthrough, so the matching
  // case's body is the only one that runs and each body ends with a jump past
  // the remaining cases.
  TypeRef subjectType = inferExprType(*s.subject);
  // A switch over an enum is exhaustive when it has no `default` and every
  // member appears (plus `nil` for a nullable enum). The check is static: an
  // enum value is an `int` at run time, so the engine cannot see the intent.
  const bool enumSubject = subjectType.isPresent() && !subjectType.isUnion() &&
                           subjectType.name != "any" && isEnumTypeName(subjectType.name);
  const std::vector<EnumMember>* enumMembers =
      enumSubject ? lookupEnumMembers(subjectType.name) : nullptr;
  std::unordered_set<std::string> coveredMembers;
  bool nilCovered = false;
  // A switch on a constant enum value (`switch (Color.RED)`) has only one
  // reachable case; requiring every member there would be a false positive.
  bool constantSubject = std::holds_alternative<LiteralExpr>(s.subject->node);
  if (!constantSubject) {
    if (const auto* member = std::get_if<MemberExpr>(&s.subject->node)) {
      std::string enumName;
      if (resolveEnumMemberPath(*member, enumName) != nullptr) constantSubject = true;
    }
  }

  int subject = compileExpr(*s.subject);

  const size_t caseCount = s.cases.size();
  std::vector<int> testStart(caseCount, 0);   // where each case's label tests begin
  std::vector<int> bodyStart(caseCount, 0);   // where each case's body begins
  std::vector<int> noMatch(caseCount, -1);    // jump taken when no label matched
  std::vector<std::vector<int>> matchJumps(caseCount);
  std::vector<int> endJumps;

  for (size_t i = 0; i < caseCount; ++i) {
    const SwitchCase& entry = s.cases[i];
    testStart[i] = currentOffset();
    auto emitConstantMatch = [&](int64_t value) {
      int reg = allocReg();
      emit(OpCode::LOADK, reg, addConstant(Value(value)));
      emit(OpCode::EQ, reg, subject, reg);
      matchJumps[i].push_back(emitJump(OpCode::JMP_IF_TRUE, reg));
      freeReg();
    };
    for (const ExprPtr& label : entry.values) {
      const int line = label->line;
      const int col = label->col;
      if (enumSubject) {
        // A switch over an enum may only compare against that enum's members.
        // An integer literal, a range or another enum would compare the
        // member's integer to an unrelated value and silently miss, and a
        // dynamic member access would hide which member it means.
        if (const auto* name = std::get_if<VariableExpr>(&label->node)) {
          const EnumMember* member = checkCaseLabelName(name->name, line, col);
          if (member == nullptr) {
            fail("a switch over enum '" + subjectType.name +
                     "' must use its members (e.g. '" + subjectType.name + "." +
                     name->name + "') as labels",
                 line, col);
          }
          auto owners = enumMemberOwners_.find(name->name);
          const std::string owner =
              (owners != enumMemberOwners_.end() && !owners->second.empty())
                  ? owners->second.front()
                  : subjectType.name;
          if (owner != subjectType.name) {
            fail("case '" + owner + "." + name->name + "' is not a member of enum '" +
                     subjectType.name + "'",
                 line, col);
          }
          if (!coveredMembers.insert(name->name).second) {
            warn("case '" + name->name + "' is repeated in this switch", line, col);
          }
          emitConstantMatch(member->value);
          continue;
        }
        if (const auto* member = std::get_if<MemberExpr>(&label->node)) {
          std::string enumName;
          const EnumMember* found = resolveEnumMemberPath(*member, enumName);
          if (!enumName.empty()) {
            if (found == nullptr) {
              fail("enum '" + enumName + "' has no member '" + member->name + "'", line, col);
            }
            if (enumName != subjectType.name) {
              fail("case '" + enumName + "." + member->name +
                       "' is not a member of enum '" + subjectType.name + "'",
                   line, col);
            }
            if (!coveredMembers.insert(member->name).second) {
              warn("case '" + enumName + "." + member->name +
                       "' is repeated in this switch",
                   line, col);
            }
            emitConstantMatch(found->value);
            continue;
          }
          fail("a switch over enum '" + subjectType.name +
                   "' must use its members (e.g. '" + subjectType.name + ".RED') as labels",
               line, col);
        }
        if (const auto* literal = std::get_if<LiteralExpr>(&label->node)) {
          if (literal->value.isNil()) {
            if (!subjectType.nullable) {
              fail("case 'nil' is not possible: enum '" + subjectType.name +
                       "' is not nullable",
                   line, col);
            }
            if (nilCovered) warn("case 'nil' is repeated in this switch", line, col);
            nilCovered = true;
            int value = compileExpr(*label);
            emit(OpCode::EQ, value, subject, value);
            matchJumps[i].push_back(emitJump(OpCode::JMP_IF_TRUE, value));
            freeReg();
            continue;
          }
        }
        if (std::holds_alternative<RangeExpr>(label->node)) {
          fail("a switch over enum '" + subjectType.name +
                   "' does not accept a range label",
               line, col);
        }
        fail("a switch over enum '" + subjectType.name +
                 "' must use its members (e.g. '" + subjectType.name + ".RED') as labels",
             line, col);
      }

      const EnumMember* enumLabel = nullptr;
      if (const auto* name = std::get_if<VariableExpr>(&label->node)) {
        enumLabel = checkCaseLabelName(name->name, line, col);
      } else if (const auto* member = std::get_if<MemberExpr>(&label->node)) {
        std::string enumName;
        enumLabel = resolveEnumMemberPath(*member, enumName);
        if (enumLabel == nullptr && !enumName.empty()) {
          fail("enum '" + enumName + "' has no member '" + member->name + "'", line, col);
        }
      }
      if (enumLabel != nullptr) {
        // A bare enum member is a fixed integer: emit the constant directly,
        // because the name is not a runtime binding.
        emitConstantMatch(enumLabel->value);
      } else if (std::holds_alternative<RangeExpr>(label->node)) {
        int range = compileExpr(*label);
        emit(OpCode::IN, range, subject, range);
        matchJumps[i].push_back(emitJump(OpCode::JMP_IF_TRUE, range));
        freeReg();
      } else {
        int value = compileExpr(*label);
        emit(OpCode::EQ, value, subject, value);
        matchJumps[i].push_back(emitJump(OpCode::JMP_IF_TRUE, value));
        freeReg();
      }
    }
    // No label matched: skip this body and fall to the next case's tests.
    noMatch[i] = emitJump(OpCode::JMP);

    bodyStart[i] = currentOffset();
    compileScopedBlock(*entry.body);
    endJumps.push_back(emitJump(OpCode::JMP));
  }

  if (enumSubject && !constantSubject) {
    const bool hasDefault = s.defaultBody != nullptr;
    const bool needNil = subjectType.nullable && !nilCovered && !hasDefault;
    std::vector<std::string> missing;
    if (!hasDefault && enumMembers != nullptr) {
      for (const EnumMember& member : *enumMembers) {
        if (coveredMembers.find(member.name) == coveredMembers.end()) {
          missing.push_back(member.name);
        }
      }
    }
    if (needNil || !missing.empty()) {
      std::string message =
          "switch on enum '" + subjectType.name + "' is not exhaustive";
      if (needNil) message += "; add 'case nil' for the nullable value";
      if (!missing.empty()) {
        message += needNil ? " and missing " : "; missing ";
        for (size_t i = 0; i < missing.size(); ++i) {
          if (i != 0) message += ", ";
          message += "'" + subjectType.name + "." + missing[i] + "'";
        }
      }
      fail(message, s.subject->line, s.subject->col);
    }
  }

  const int defaultStart = currentOffset();
  if (s.defaultBody) compileScopedBlock(*s.defaultBody);
  const int end = currentOffset();

  for (size_t i = 0; i < caseCount; ++i) {
    for (int jump : matchJumps[i]) patchJump(jump, bodyStart[i]);
    const int target = (i + 1 < caseCount) ? testStart[i + 1] : defaultStart;
    patchJump(noMatch[i], target);
  }
  for (int jump : endJumps) patchJump(jump, end);

  freeReg();  // release the subject register
}

// ------------------------------------------------------------------ match (6.10.1)
//
// `match` is sugar over opcodes that already exist: `EQ`, `IN`, `GETTABLE`, `LT`
// and a call to a builtin every backend seeds (`type`, `len`, `$slice`). No
// opcode, no runtime type and no VM change are involved, so the VM, the AOT
// backend and WebAssembly agree by construction.

namespace {

bool patternIsCatchAll(const Pattern& pattern) {
  return std::holds_alternative<WildcardPattern>(pattern.node) ||
         std::holds_alternative<BindingPattern>(pattern.node);
}

bool patternBinds(const Pattern& pattern) {
  if (std::holds_alternative<BindingPattern>(pattern.node)) return true;
  if (const auto* error = std::get_if<ErrorPattern>(&pattern.node)) return !error->binding.empty();
  if (const auto* structure = std::get_if<StructPattern>(&pattern.node)) {
    for (const auto& field : structure->fields) {
      if (field.second && patternBinds(*field.second)) return true;
    }
  }
  if (const auto* array = std::get_if<ArrayPattern>(&pattern.node)) {
    for (const PatternPtr& element : array->elements) {
      if (element && patternBinds(*element)) return true;
    }
    if (array->rest && patternBinds(*array->rest)) return true;
  }
  return false;
}

bool literalIsNil(const Expr& value) {
  const auto* literal = std::get_if<LiteralExpr>(&value.node);
  return literal != nullptr && literal->value.isNil();
}

bool literalIsBool(const Expr& value, bool expected) {
  const auto* literal = std::get_if<LiteralExpr>(&value.node);
  return literal != nullptr && literal->value.isBool() && literal->value.asBool() == expected;
}

}  // namespace

void Compiler::requirePatternBuiltin(const std::string& name, int line, int col) {
  LocalVar local;
  if (resolveLocal(name, local) || currentUpvalueNames_.count(name) != 0 ||
      declaredGlobals_.count(name) != 0) {
    fail("a pattern needs the builtin '" + name + "', which this program shadows", line, col);
  }
}

int Compiler::compilePatternValue(const Expr& value, int line, int col) {
  if (const auto* variable = std::get_if<VariableExpr>(&value.node)) {
    LocalVar local;
    bool immutable = false;
    if (resolveLocal(variable->name, local)) {
      if (!local.isImmutable) {
        fail("a pattern value must be constant; '" + variable->name + "' is mutable", line, col);
      }
      immutable = true;
    } else {
      for (FuncState* frame = funcStack_.empty() ? nullptr : &funcStack_.back(); frame != nullptr;
           frame = frame->enclosing) {
        if (resolveLocalIn(frame->scopes, variable->name, local)) {
          if (!local.isImmutable) {
            fail("a pattern value must be constant; '" + variable->name + "' is mutable", line,
                 col);
          }
          immutable = true;
          break;
        }
      }
    }
    if (!immutable && globalConsts_.find(variable->name) == globalConsts_.end()) {
      // A bare enum member is a fixed value that is not a runtime binding.
      std::string reason;
      if (const EnumMember* member = lookupBareEnumMember(variable->name, reason)) {
        int reg = allocReg();
        emit(OpCode::LOADK, reg, addConstant(Value(member->value)));
        return reg;
      }
      if (!reason.empty()) fail(reason, line, col);
      fail("a pattern value must be a literal, a constant name or an enum member; write 'let " +
               variable->name + "' to bind the subject",
           line, col);
    }
    return compileExpr(value);
  }
  if (const auto* member = std::get_if<MemberExpr>(&value.node)) {
    std::string enumName;
    if (const EnumMember* found = resolveEnumMemberPath(*member, enumName)) {
      int reg = allocReg();
      emit(OpCode::LOADK, reg, addConstant(Value(found->value)));
      return reg;
    }
    if (!enumName.empty()) {
      fail("enum '" + enumName + "' has no member '" + member->name + "'", line, col);
    }
    fail("a pattern value must be a literal, a constant name or an enum member", line, col);
  }
  if (const auto* unary = std::get_if<UnaryExpr>(&value.node)) {
    if ((unary->op == Tok::Minus || unary->op == Tok::Plus) && unary->operand &&
        std::holds_alternative<LiteralExpr>(unary->operand->node)) {
      return compileExpr(value);
    }
  }
  if (!std::holds_alternative<LiteralExpr>(value.node)) {
    fail("a pattern value must be a literal, a constant name or an enum member", line, col);
  }
  return compileExpr(value);
}

bool Compiler::emitPatternTest(const Pattern& pattern, int subject, const TypeRef& valueType,
                               std::vector<PatternBinding>& bindings, std::vector<int>& failJumps) {
  const int line = pattern.line;
  const int col = pattern.col;
  // A refutable test emits `JMP_IF_FALSE -> failJumps` and falls through on a
  // match, so a nested pattern that fails never reaches the next test.
  auto typeTest = [&](const std::string& expectedType) {
    requirePatternBuiltin("type", line, col);
    int actual = compileHelperCall("type", {subject}, line, col);
    int expected = allocReg();
    emit(OpCode::LOADK, expected, addConstant(Value(expectedType)));
    emit(OpCode::EQ, expected, actual, expected);
    failJumps.push_back(emitJump(OpCode::JMP_IF_FALSE, expected));
    freeReg(nextReg_ - actual);
  };

  return std::visit(
      [&](const auto& node) -> bool {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, WildcardPattern>) {
          return true;
        } else if constexpr (std::is_same_v<T, BindingPattern>) {
          bindings.push_back(PatternBinding{node.name, valueType, subject, line, col});
          return true;
        } else if constexpr (std::is_same_v<T, LiteralPattern>) {
          int value = compilePatternValue(*node.value, line, col);
          emit(OpCode::EQ, value, subject, value);
          failJumps.push_back(emitJump(OpCode::JMP_IF_FALSE, value));
          freeReg();
          return false;
        } else if constexpr (std::is_same_v<T, RangePattern>) {
          // `IN` raises on a non-integer, so the range is only tested on an
          // integer subject; the type test keeps the pattern total.
          typeTest("int");
          RangeExpr range;
          range.start = node.begin;
          range.end = node.end;
          range.inclusive = node.inclusive;
          int result = compileRange(range, line, col);
          emit(OpCode::IN, result, subject, result);
          failJumps.push_back(emitJump(OpCode::JMP_IF_FALSE, result));
          freeReg();
          return false;
        } else if constexpr (std::is_same_v<T, TypePattern>) {
          typeTest(node.name);
          return false;
        } else if constexpr (std::is_same_v<T, ErrorPattern>) {
          typeTest("error");
          if (!node.binding.empty()) {
            bindings.push_back(PatternBinding{node.binding, TypeRef{"error"}, subject, line, col});
          }
          return false;
        } else if constexpr (std::is_same_v<T, StructPattern>) {
          const bool isClass = classNames_.count(node.typeName) != 0;
          const auto definition = structDefs_.find(node.typeName);
          if (!isClass && definition == structDefs_.end()) {
            fail("unknown type '" + node.typeName + "' in a struct pattern", line, col);
          }
          // A struct is erased to a map, so the runtime can only prove "is a
          // map"; a class instance carries its class name.
          typeTest(isClass ? node.typeName : std::string("map"));
          const std::vector<StructField>* fields =
              definition == structDefs_.end() ? nullptr : &definition->second;
          for (const auto& field : node.fields) {
            TypeRef fieldType;
            if (fields != nullptr) {
              for (const StructField& declared : *fields) {
                if (declared.name == field.first) {
                  fieldType = declared.type;
                  break;
                }
              }
            }
            // A member read: the negative key is the name's constant index,
            // which is what tells the VM to use `memberGet` (a class instance
            // rejects `indexGet`).
            int value = allocReg();
            emit(OpCode::GETTABLE, value, subject, -addString(field.first) - 1);
            if (field.second) {
              emitPatternTest(*field.second, value, fieldType, bindings, failJumps);
            }
          }
          return false;
        } else if constexpr (std::is_same_v<T, ArrayPattern>) {
          typeTest("array");
          requirePatternBuiltin("len", line, col);
          int length = compileHelperCall("len", {subject}, line, col);
          int wanted = allocReg();
          emit(OpCode::LOADK, wanted,
               addConstant(Value(static_cast<int64_t>(node.elements.size()))));
          if (node.rest) {
            int tooShort = allocReg();
            emit(OpCode::LT, tooShort, length, wanted);
            failJumps.push_back(emitJump(OpCode::JMP_IF_TRUE, tooShort));
          } else {
            emit(OpCode::EQ, wanted, length, wanted);
            failJumps.push_back(emitJump(OpCode::JMP_IF_FALSE, wanted));
          }
          freeReg(nextReg_ - length);
          for (size_t i = 0; i < node.elements.size(); ++i) {
            // `value` is allocated below the index so `freeReg()` can pop the
            // index and leave the element alive for a nested binding.
            int value = allocReg();
            int index = allocReg();
            emit(OpCode::LOADK, index, addConstant(Value(static_cast<int64_t>(i))));
            emit(OpCode::GETTABLE, value, subject, index);
            freeReg();
            emitPatternTest(*node.elements[i], value, TypeRef{}, bindings, failJumps);
          }
          if (node.rest) {
            int start = allocReg();
            emit(OpCode::LOADK, start,
                 addConstant(Value(static_cast<int64_t>(node.elements.size()))));
            int end = allocReg();
            emit(OpCode::LOADK, end, addConstant(Value()));
            int step = allocReg();
            emit(OpCode::LOADK, step, addConstant(Value()));
            int rest = compileHelperCall("$slice", {subject, start, end, step}, line, col);
            emit(OpCode::MOVE, start, rest);
            freeReg(nextReg_ - start - 1);  // keep `start`, now holding the rest
            emitPatternTest(*node.rest, start, TypeRef{"array"}, bindings, failJumps);
          }
          return false;
        }
        return false;
      },
      pattern.node);
}

TypeRef Compiler::patternNarrowType(const Pattern& pattern) const {
  if (const auto* type = std::get_if<TypePattern>(&pattern.node)) return TypeRef{type->name};
  if (std::holds_alternative<ErrorPattern>(pattern.node)) return TypeRef{"error"};
  if (const auto* structure = std::get_if<StructPattern>(&pattern.node)) {
    // A class pattern proves the class; a struct pattern only proves "is a map",
    // which narrows nothing.
    if (classNames_.count(structure->typeName) != 0) return TypeRef{structure->typeName};
  }
  if (const auto* literal = std::get_if<LiteralPattern>(&pattern.node)) {
    if (literalIsNil(*literal->value)) return TypeRef{"nil"};
  }
  return TypeRef{};
}

void Compiler::checkMatchExhaustive(const Expr& subject, const std::vector<MatchArm>& arms,
                                    bool hasDefault, const TypeRef& subjectType) {
  // A catch-all without a guard makes the match exhaustive whatever the subject
  // is; a guarded one can fall through, so it proves nothing.
  bool catchAll = false;
  std::unordered_set<std::string> coveredTypes;
  std::unordered_set<std::string> coveredMembers;
  bool coveredNil = false;
  bool coveredTrue = false;
  bool coveredFalse = false;

  for (const MatchArm& arm : arms) {
    const bool guarded = arm.guard != nullptr;
    for (const PatternPtr& pattern : arm.patterns) {
      if (!pattern) continue;
      if (patternIsCatchAll(*pattern) && !guarded) catchAll = true;
      if (guarded) continue;  // a guard can fail, so it covers nothing
      std::visit(
          [&](const auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, TypePattern>) {
              // A class pattern is a runtime type test, but a subclass instance
              // reports its own class name, so it cannot prove the alternative
              // is gone; only the builtin runtime types count.
              if (classNames_.count(node.name) == 0) coveredTypes.insert(node.name);
            } else if constexpr (std::is_same_v<T, ErrorPattern>) {
              coveredTypes.insert("error");
            } else if constexpr (std::is_same_v<T, LiteralPattern>) {
              if (literalIsNil(*node.value)) {
                coveredNil = true;
              } else if (literalIsBool(*node.value, true)) {
                coveredTrue = true;
              } else if (literalIsBool(*node.value, false)) {
                coveredFalse = true;
              } else if (const auto* member = std::get_if<MemberExpr>(&node.value->node)) {
                std::string enumName;
                if (const EnumMember* found = resolveEnumMemberPath(*member, enumName)) {
                  coveredMembers.insert(found->name);
                }
              } else if (const auto* variable = std::get_if<VariableExpr>(&node.value->node)) {
                std::string reason;
                if (const EnumMember* found = lookupBareEnumMember(variable->name, reason)) {
                  coveredMembers.insert(found->name);
                }
              }
            }
          },
          pattern->node);
    }
  }
  if (catchAll || hasDefault) return;

  const int line = subject.line;
  const int col = subject.col;
  const std::string subjectName = subjectType.isPresent() ? subjectType.name : std::string();

  auto missingMessage = [&](const std::vector<std::string>& missing) {
    std::string message = "match on ";
    message += subjectName.empty() ? "the subject" : "'" + subjectName + "'";
    message += " is not exhaustive; missing ";
    for (size_t i = 0; i < missing.size(); ++i) {
      if (i != 0) message += ", ";
      message += "'" + missing[i] + "'";
    }
    return message;
  };

  // `bool` has two values, so the two literals cover it.
  if (subjectType.isPresent() && !subjectType.isUnion() && !subjectType.nullable &&
      subjectType.name == "bool") {
    if (coveredTrue && coveredFalse) return;
    fail("match on 'bool' is not exhaustive; add 'case false' or a 'default' arm", line, col);
  }

  // An enum subject must cover every member, plus `nil` when it is nullable.
  if (subjectType.isPresent() && !subjectType.isUnion() && subjectType.name != "any" &&
      isEnumTypeName(subjectType.name)) {
    std::vector<std::string> missing;
    if (const std::vector<EnumMember>* members = lookupEnumMembers(subjectType.name)) {
      for (const EnumMember& member : *members) {
        if (coveredMembers.count(member.name) == 0) {
          missing.push_back(subjectType.name + "." + member.name);
        }
      }
    }
    if (subjectType.nullable && !coveredNil) missing.push_back("nil");
    if (missing.empty()) return;
    fail(missingMessage(missing), line, col);
  }

  // A union (or a nullable type) is exhaustive when every alternative has a
  // type pattern.
  std::vector<std::string> alternatives;
  if (subjectType.isPresent() && subjectType.name != "any") {
    alternatives = subjectType.members();
  }
  const bool needsNil = subjectType.nullable;
  if (!alternatives.empty() || needsNil) {
    std::vector<std::string> missing;
    for (const std::string& alternative : alternatives) {
      if (coveredTypes.count(alternative) == 0) missing.push_back(alternative);
    }
    if (needsNil && !coveredNil) missing.push_back("nil");
    if (missing.empty()) return;
    // A single runtime type has no alternatives to list; the fix is a catch-all
    // (or the type pattern that matches every value of it).
    if (!subjectType.isUnion() && !needsNil) {
      fail("match on '" + subjectName + "' is not exhaustive; add a 'default' arm", line, col);
    }
    fail(missingMessage(missing), line, col);
  }

  fail("match on " + (subjectName.empty() ? std::string("the subject") : "'" + subjectName + "'") +
           " is not exhaustive; add a 'default' arm",
       line, col);
}

void Compiler::checkMatchArms(const std::vector<MatchArm>& arms) {
  // An or-pattern cannot bind: the arm body would see a name only one of the
  // alternatives produced. A catch-all makes every later pattern and arm
  // unreachable unless a guard can still fail.
  for (size_t i = 0; i < arms.size(); ++i) {
    const MatchArm& arm = arms[i];
    for (size_t k = 0; k < arm.patterns.size(); ++k) {
      const PatternPtr& pattern = arm.patterns[k];
      if (!pattern) continue;
      if (arm.patterns.size() > 1 && patternBinds(*pattern)) {
        fail("an arm with several patterns cannot bind names; split it into one arm per pattern",
             pattern->line, pattern->col);
      }
      if (patternIsCatchAll(*pattern) && arm.guard == nullptr &&
          (k + 1 < arm.patterns.size() || i + 1 < arms.size())) {
        fail("unreachable pattern after a catch-all; a 'let'/'_' pattern must be the last one",
             pattern->line, pattern->col);
      }
    }
  }
}

void Compiler::compileMatch(const MatchStmt& s) {
  const TypeRef subjectType = inferExprType(*s.subject);
  checkMatchArms(s.arms);
  checkMatchExhaustive(*s.subject, s.arms, s.defaultBody != nullptr, subjectType);

  const int subject = compileExpr(*s.subject);
  const int base = nextReg_;
  const NarrowingState saved = narrowing_;

  const size_t armCount = s.arms.size();
  std::vector<int> testStart(armCount, 0);
  std::vector<int> bodyStart(armCount, 0);
  std::vector<std::vector<int>> matchJumps(armCount);
  std::vector<std::vector<int>> guardJumps(armCount);
  std::vector<int> noMatch(armCount, -1);
  std::vector<int> endJumps;

  for (size_t i = 0; i < armCount; ++i) {
    const MatchArm& arm = s.arms[i];
    testStart[i] = currentOffset();
    std::vector<PatternBinding> bindings;
    std::vector<int> pendingFails;
    for (const PatternPtr& pattern : arm.patterns) {
      const int patternStart = currentOffset();
      for (int jump : pendingFails) patchJump(jump, patternStart);
      pendingFails.clear();
      emitPatternTest(*pattern, subject, subjectType, bindings, pendingFails);
      // A matching pattern falls through to here; the body start is patched
      // once every pattern of the arm has been emitted.
      matchJumps[i].push_back(emitJump(OpCode::JMP));
    }
    const int fallThrough = currentOffset();
    for (int jump : pendingFails) patchJump(jump, fallThrough);
    noMatch[i] = emitJump(OpCode::JMP);

    bodyStart[i] = currentOffset();
    for (int jump : matchJumps[i]) patchJump(jump, bodyStart[i]);

    // The pattern test proves the type, so the arm body sees the subject
    // narrowed (PHASE 6.7.4's narrowing, reused).
    narrowing_ = saved;
    if (arm.patterns.size() == 1) {
      const TypeRef narrowed = patternNarrowType(*arm.patterns.front());
      if (narrowed.isPresent()) narrowTo(narrowing_, *s.subject, narrowed);
    }
    pushScope();
    for (const PatternBinding& binding : bindings) {
      const int slot = declareLocal(binding.name, true, binding.type);
      if (boxLocals_) {
        int box = emitBoxNew(binding.reg, binding.line, binding.col);
        emit(OpCode::DECLLOCAL, box, slot);
        freeReg();
      } else {
        emit(OpCode::DECLLOCAL, binding.reg, slot);
      }
    }
    // The bound values live in locals now, so the test registers are dead.
    if (nextReg_ > base) freeReg(nextReg_ - base);
    if (arm.guard) {
      int guard = compileExpr(*arm.guard);
      guardJumps[i].push_back(emitJump(OpCode::JMP_IF_FALSE, guard));
      freeReg();
    }
    if (const auto* block = std::get_if<BlockStmt>(&arm.body->node)) {
      compileBlockBody(*block);
    } else {
      compileStmt(*arm.body);
    }
    emitDeferredBlocks(scopes_.size());
    endJumps.push_back(emitJump(OpCode::JMP));
    popScope();
    if (nextReg_ > base) freeReg(nextReg_ - base);
  }

  narrowing_ = saved;
  const int defaultStart = currentOffset();
  if (s.defaultBody) compileScopedBlock(*s.defaultBody);
  const int end = currentOffset();

  for (size_t i = 0; i < armCount; ++i) {
    const int target = (i + 1 < armCount) ? testStart[i + 1] : defaultStart;
    patchJump(noMatch[i], target);
    for (int jump : guardJumps[i]) patchJump(jump, target);
  }
  for (int jump : endJumps) patchJump(jump, end);
  freeReg();  // the subject
}

int Compiler::compileMatchExpr(const MatchExpr& s) {
  const TypeRef subjectType = inferExprType(*s.subject);
  checkMatchArms(s.arms);
  checkMatchExhaustive(*s.subject, s.arms, s.defaultValue != nullptr, subjectType);

  const int subject = compileExpr(*s.subject);
  // A value the static check could not prove (a subject whose runtime type is
  // outside the one it was declared with) answers nil instead of whatever the
  // last failed test left in the slot.
  const int result = allocReg();
  emit(OpCode::LOADK, result, addConstant(Value()));
  const int base = nextReg_;
  const NarrowingState saved = narrowing_;

  const size_t armCount = s.arms.size();
  std::vector<int> testStart(armCount, 0);
  std::vector<int> bodyStart(armCount, 0);
  std::vector<std::vector<int>> matchJumps(armCount);
  std::vector<std::vector<int>> guardJumps(armCount);
  std::vector<int> noMatch(armCount, -1);
  std::vector<int> endJumps;

  for (size_t i = 0; i < armCount; ++i) {
    const MatchArm& arm = s.arms[i];
    testStart[i] = currentOffset();
    std::vector<PatternBinding> bindings;
    std::vector<int> pendingFails;
    for (const PatternPtr& pattern : arm.patterns) {
      const int patternStart = currentOffset();
      for (int jump : pendingFails) patchJump(jump, patternStart);
      pendingFails.clear();
      emitPatternTest(*pattern, subject, subjectType, bindings, pendingFails);
      matchJumps[i].push_back(emitJump(OpCode::JMP));
    }
    const int fallThrough = currentOffset();
    for (int jump : pendingFails) patchJump(jump, fallThrough);
    noMatch[i] = emitJump(OpCode::JMP);

    bodyStart[i] = currentOffset();
    for (int jump : matchJumps[i]) patchJump(jump, bodyStart[i]);

    narrowing_ = saved;
    if (arm.patterns.size() == 1) {
      const TypeRef narrowed = patternNarrowType(*arm.patterns.front());
      if (narrowed.isPresent()) narrowTo(narrowing_, *s.subject, narrowed);
    }
    pushScope();
    for (const PatternBinding& binding : bindings) {
      const int slot = declareLocal(binding.name, true, binding.type);
      if (boxLocals_) {
        int box = emitBoxNew(binding.reg, binding.line, binding.col);
        emit(OpCode::DECLLOCAL, box, slot);
        freeReg();
      } else {
        emit(OpCode::DECLLOCAL, binding.reg, slot);
      }
    }
    if (nextReg_ > base) freeReg(nextReg_ - base);
    if (arm.guard) {
      int guard = compileExpr(*arm.guard);
      guardJumps[i].push_back(emitJump(OpCode::JMP_IF_FALSE, guard));
      freeReg();
    }
    const int value = compileExpr(*arm.value);
    emit(OpCode::MOVE, result, value);
    freeReg();  // the arm's value
    endJumps.push_back(emitJump(OpCode::JMP));
    popScope();
    if (nextReg_ > base) freeReg(nextReg_ - base);
  }

  narrowing_ = saved;
  const int defaultStart = currentOffset();
  if (s.defaultValue) {
    const int value = compileExpr(*s.defaultValue);
    emit(OpCode::MOVE, result, value);
    freeReg();
  }
  const int end = currentOffset();

  for (size_t i = 0; i < armCount; ++i) {
    const int target = (i + 1 < armCount) ? testStart[i + 1] : defaultStart;
    patchJump(noMatch[i], target);
    for (int jump : guardJumps[i]) patchJump(jump, target);
  }
  for (int jump : endJumps) patchJump(jump, end);

  // Answer the value in the subject's slot, the lowest register of the two, so
  // the caller frees it like any other expression (`compileTernary` does the
  // same with its condition).
  emit(OpCode::MOVE, subject, result);
  freeReg();  // the result slot
  return subject;
}

size_t Compiler::loopTarget(const std::string& label) const {
  if (label.empty()) return loops_.empty() ? 0 : loops_.size() - 1;
  for (size_t i = loops_.size(); i-- > 0;) {
    if (loops_[i].label == label) return i;
  }
  return loops_.size();
}

void Compiler::compileBreak(const Stmt& stmt) {
  if (loops_.empty()) fail("'break' outside of a loop", stmt.line, stmt.col);
  const std::string& label = std::get<BreakStmt>(stmt.node).label;
  size_t target = loopTarget(label);
  if (target >= loops_.size()) {
    fail("unknown loop label '" + label + "'", stmt.line, stmt.col);
  }
  // A `break` that would leave a `defer` body is rejected: the deferred block
  // is inlined at the scope exit, so jumping out of it mid-teardown would make
  // the order in which deferred blocks run ambiguous (and could re-enter the
  // same block while it is being emitted). A loop declared inside the deferred
  // body sits above `loopDepth` and is still allowed.
  if (!deferStack_.empty() && deferStack_.back().loopDepth > target) {
    fail("'break' is not allowed inside a 'defer' block", stmt.line, stmt.col);
  }
  emitDeferredBlocks(loops_[target].deferMinDepth);
  int jump = emitJump(OpCode::JMP);
  loops_[target].breaks.push_back(jump);
}

void Compiler::compileContinue(const Stmt& stmt) {
  if (loops_.empty()) fail("'continue' outside of a loop", stmt.line, stmt.col);
  const std::string& label = std::get<ContinueStmt>(stmt.node).label;
  size_t target = loopTarget(label);
  if (target >= loops_.size()) {
    fail("unknown loop label '" + label + "'", stmt.line, stmt.col);
  }
  if (!deferStack_.empty() && deferStack_.back().loopDepth > target) {
    fail("'continue' is not allowed inside a 'defer' block", stmt.line, stmt.col);
  }
  emitDeferredBlocks(loops_[target].deferMinDepth);
  int jump = emitJump(OpCode::JMP);
  loops_[target].continues.push_back(jump);
}

void Compiler::compileDefer(const DeferStmt& stmt) {
  if (!inFunction_) {
    fail("'defer' outside of a function", currentLine_, currentCol_);
  }
  if (!stmt.body) {
    fail("internal compiler error: defer body is missing", currentLine_, currentCol_);
  }
  // The block is not emitted where it appears: it is queued on the enclosing
  // scope and emitted (LIFO) at every point where that scope exits. Registering
  // it here, rather than emitting, is what lets the same source block run on
  // fall-through, `return` and `break`/`continue` alike.
  scopes_.back().defers.push_back(stmt.body);
}

void Compiler::emitDeferredBlocks(size_t minDepth) {
  if (minDepth == 0) minDepth = 1;
  // Snapshot the depth: compiling a deferred body pushes and pops its own
  // scope, so `scopes_` changes size during the loop below.
  const size_t topDepth = scopes_.size();
  for (size_t depth = topDepth; depth >= minDepth; --depth) {
    // Copy the list: compiling a deferred body may append to (and reallocate)
    // `scopes_`, which would invalidate a reference into the scope.
    std::vector<StmtPtr> defers = scopes_[depth - 1].defers;
    for (auto it = defers.rbegin(); it != defers.rend(); ++it) {
      // Mark the boundary so a `return`/`break`/`continue` that would leave
      // this body is rejected while it is compiled.
      deferStack_.push_back(DeferCtx{loops_.size()});
      compileScopedBlock(**it);
      deferStack_.pop_back();
    }
    if (depth == minDepth) break;  // size_t: stop before it wraps around
  }
}

// ---------------------------------------------------------------- expressions

int Compiler::compileVariable(const std::string& name, int line, int col) {
  LocalVar local;
  int reg = allocReg();
  // A read of a `native fn`/`extern "C"` binding is a use of a host function.
  // Record it whether it is a global, a local or a captured upvalue: the AOT
  // backend has no host, so it must reject a use it cannot resolve from a stub
  // rather than emit a binary that calls nil (PHASE 7f.2). A captured native
  // (`fn square(x) { return pow(x, 2.0); }` where `pow` is a module-level
  // `native fn`) reaches the body as a `GETUPVAL`, which leaves no `GETGLOBAL`
  // for the lowerer to count.
  if (nativeSigFor(name) != nullptr) recordNativeUse(name);
  // Every read of a `@Deprecated` binding warns, whatever the enclosing
  // expression does with it: a call, a callback reference and `let g = old`
  // all name the deprecated function. The check must run before the branches
  // below because `resolveUpvalue` records a capture and cannot be called
  // twice.
  const Deprecation deprecation = deprecationFor(name);
  if (resolveLocal(name, local)) {
    if (deprecation.present) warnDeprecated(name, line, col, deprecation);
    if (local.boxed) {
      int box = allocReg();
      emit(OpCode::GETLOCAL, box, local.slot);
      int zero = emitZeroReg();
      emit(OpCode::GETTABLE, reg, box, zero);
      freeReg(2);
    } else {
      emit(OpCode::GETLOCAL, reg, local.slot);
    }
  } else if (int upvalue = resolveUpvalue(name); upvalue >= 0) {
    if (deprecation.present) warnDeprecated(name, line, col, deprecation);
    // Captured by an enclosing function: a shared cell reached through the
    // closure's upvalue list (PHASE 6b). A boxed capture is read through its
    // one-element array (PHASE 11.2.3).
    if (bc_.upvalues[static_cast<size_t>(upvalue)].boxed) {
      int box = allocReg();
      emit(OpCode::GETUPVAL, box, upvalue);
      int zero = emitZeroReg();
      emit(OpCode::GETTABLE, reg, box, zero);
      freeReg(2);
    } else {
      emit(OpCode::GETUPVAL, reg, upvalue);
    }
  } else {
    // A global that is not deprecated yet may become one through an import
    // compiled later in the file (a hoisted function runs before its `import`
    // statement), so the read is queued and resolved at chunk end.
    if (deprecation.present) {
      warnDeprecated(name, line, col, deprecation);
    } else {
      pendingGlobalReads_.push_back(PendingGlobalRead{name, line, col});
    }
    emit(OpCode::GETGLOBAL, reg, addString(importBindingName(name)));
  }
  return reg;
}

int Compiler::compileCall(const CallExpr& call, int line, int col) {
  // A call to a declared `native fn` is checked against its signature: arity
  // must match and each argument must be assignable to its parameter type.
  // Types are metadata only, so the emitted code is the same either way.
  if (const auto* callee = std::get_if<VariableExpr>(&call.callee->node)) {
    if (const NativeSig* sig = nativeSigFor(callee->name)) {
      if (!call.typeArgs.empty()) {
        fail("'" + callee->name + "' is not generic; remove the type arguments", line, col);
      }
      checkNativeCall(callee->name, *sig, captureCallArgs(call), line, col);
    } else if (LocalVar shadowing; !resolveLocal(callee->name, shadowing)) {
      // A direct call to a user function is checked the same way, using the
      // parameter list the declaration recorded. A local of the same name
      // shadows the global function, so its signature no longer applies (the
      // callee is a value of unknown type). `compileAssign` erases the entry
      // when the name is reassigned, so this only fires for a binding that is
      // still the declared function.
      auto params = functionParams_.find(callee->name);
      if (params != functionParams_.end()) {
        auto typeParams = functionTypeParams_.find(callee->name);
        static const std::vector<std::string> noTypeParams;
        checkUserCall(callee->name, params->second,
                      typeParams == functionTypeParams_.end() ? noTypeParams : typeParams->second,
                      call.typeArgs, captureCallArgs(call), line, col);
      }
    }
  }

  // `CALL` reads a contiguous window, so the callee and every argument must be
  // in consecutive registers. The counter discipline of `compileExpr` already
  // guarantees it; the check turns a future regression into a clear error.
  // A member callee (`std.math.pow(...)`) records the call site so a qualified
  // call to a module's native export is checked against its signature
  // (PHASE 7f.2). The argument types are captured here, while the scopes are
  // open, because the check itself runs later, at flush time.
  const MemberExpr* savedCalleeMember = callCalleeMember_;
  NativeCallArgs savedCalleeArgs = std::move(callCalleeArgs_);
  if (const auto* member = std::get_if<MemberExpr>(&call.callee->node)) {
    callCalleeMember_ = member;
    callCalleeArgs_ = captureCallArgs(call);
  }
  int callee = compileExpr(*call.callee);
  callCalleeMember_ = savedCalleeMember;
  callCalleeArgs_ = std::move(savedCalleeArgs);
  // A member callee (`xs.push(i)`) reads the method only to call it, so the
  // access is marked and the VM resolves it through its bound-method cache
  // instead of allocating a closure per call. The marked value never escapes,
  // so `xs.push == xs.push` still compares two fresh closures.
  std::size_t memberAccessAt = 0;
  bool memberCallee = false;
  if (!bc_.code.empty() && bc_.code.back().op == OpCode::GETTABLE && bc_.code.back().a == callee &&
      bc_.code.back().c < 0) {
    memberAccessAt = bc_.code.size() - 1;
    memberCallee = true;
  }
  for (const auto& arg : call.args) {
    int expected = nextReg_;
    int reg = compileExpr(*arg);
    if (reg != expected) {
      fail("internal compiler error: call arguments are not contiguous", line, col);
    }
  }

  currentLine_ = line;
  currentCol_ = col;
  emit(OpCode::CALL, callee, static_cast<int>(call.args.size()));
  if (memberCallee) bc_.code[memberAccessAt].e = 1;
  freeReg(static_cast<int>(call.args.size()));
  return callee;
}

int Compiler::compileAssign(const AssignExpr& assign, int line, int col) {
  // An enum member is a compile-time constant, not a storage location.
  if (const auto* member = std::get_if<MemberExpr>(&assign.target->node)) {
    std::string enumName;
    resolveEnumMemberPath(*member, enumName);
    if (!enumName.empty()) {
      fail("cannot assign to enum member '" + enumName + "." + member->name + "'", line,
           col);
    }
    std::string root;
    std::vector<std::string> parts;
    if (!member->safe && flattenMemberPath(*member, root, parts)) {
      std::string full = root;
      for (const std::string& part : parts) full += "." + part;
      if (isEnumTypeName(full)) {
        fail("cannot assign to enum '" + full + "'", line, col);
      }
    }
  }
  if (const auto* target = std::get_if<VariableExpr>(&assign.target->node)) {
    const std::string& name = target->name;
    if (isEnumTypeName(name)) {
      fail("cannot assign to enum '" + name + "'", line, col);
    }
    LocalVar local;
    bool isLocal = resolveLocal(name, local);

    if (isLocal && local.isImmutable) {
      fail("cannot assign to immutable variable '" + name + "'", line, col);
    }
    // A captured local of an enclosing function becomes an upvalue read/write
    // on the shared cell (PHASE 6b). The lookup must happen after the compile
    // of the value below only insofar as register allocation is concerned;
    // doing it first keeps the resolution stable and mirrors `compileVariable`.
    int upvalueSlot = isLocal ? -1 : resolveUpvalue(name);
    if (!isLocal && upvalueSlot < 0 && globalConsts_.find(name) != globalConsts_.end()) {
      fail("cannot assign to immutable variable '" + name + "'", line, col);
    }

    // A local of a suspending async body, and an upvalue that captures one, is
    // a box (a one-element array); the read and the write go through it
    // (PHASE 11.2.3).
    const bool localBoxed = isLocal && local.boxed;
    const bool upvalueBoxed =
        upvalueSlot >= 0 && bc_.upvalues[static_cast<size_t>(upvalueSlot)].boxed;
    auto readTarget = [&](int dest) {
      if (isLocal) {
        if (localBoxed) {
          int box = allocReg();
          emit(OpCode::GETLOCAL, box, local.slot);
          int zero = emitZeroReg();
          emit(OpCode::GETTABLE, dest, box, zero);
          freeReg(2);
        } else {
          emit(OpCode::GETLOCAL, dest, local.slot);
        }
      } else if (upvalueSlot >= 0) {
        if (upvalueBoxed) {
          int box = allocReg();
          emit(OpCode::GETUPVAL, box, upvalueSlot);
          int zero = emitZeroReg();
          emit(OpCode::GETTABLE, dest, box, zero);
          freeReg(2);
        } else {
          emit(OpCode::GETUPVAL, dest, upvalueSlot);
        }
      } else {
        emit(OpCode::GETGLOBAL, dest, addString(importBindingName(name)));
      }
    };
    auto writeTarget = [&](int value) {
      if (isLocal) {
        if (localBoxed) {
          emitBoxedLocalWrite(local.slot, value, line, col);
        } else {
          emit(OpCode::SETLOCAL, value, local.slot);
        }
      } else if (upvalueSlot >= 0) {
        if (upvalueBoxed) {
          emitBoxedUpvalueWrite(upvalueSlot, value, line, col);
        } else {
          emit(OpCode::SETUPVAL, value, upvalueSlot);
        }
      } else {
        emitAssignGlobal(value, importBindingName(name));
      }
    };

    // Type check (PHASE 6.5): a plain assignment must respect the binding's
    // declared or inferred type. Compound assignments (+=, ...) are left alone
    // because their result type is not tracked statically.
    if (assign.op == Tok::Eq) {
      TypeRef assignedType = inferExprType(*assign.value);
      TypeRef targetType;
      if (isLocal) {
        targetType = local.type;
      } else if (upvalueSlot < 0) {
        lookupGlobalType(name, targetType);
      }
      if (targetType.isPresent()) {
        checkAssignable(assignedType, targetType, "'" + name + "'", assign.value->line,
                        assign.value->col);
      }
      // The write re-establishes the flow narrowing from the value just
      // stored; an unknown value clears it and falls back to the declared
      // type. A nested function's own slots are never narrowed, so the local
      // entry is only meaningful for this frame.
      if (isLocal) {
        if (assignedType.isPresent()) {
          narrowing_.locals[local.slot] = assignedType;
        } else {
          narrowing_.locals.erase(local.slot);
        }
      } else if (upvalueSlot < 0) {
        if (assignedType.isPresent()) {
          narrowing_.globals[name] = assignedType;
        } else {
          narrowing_.globals.erase(name);
        }
      }
      // A global function is a first-class value: `f = (x, y) => x + y;`
      // replaces it with a function of a different arity. The recorded
      // parameter list describes the *declaration*, so it stops applying the
      // moment the name is reassigned — a later `f(1)` must fall through to the
      // run-time guard rather than be rejected against a stale signature.
      if (!isLocal && upvalueSlot < 0) {
        functionParams_.erase(name);
        functionTypeParams_.erase(name);
      }
    }

    if (assign.op == Tok::Eq) {
      int value = compileExpr(*assign.value);
      writeTarget(value);
      // The value is compiled first, so `old = old;` still reports the read.
      clearFunctionFlags(name);
      return value;
    }

    if (isUpdateOp(assign.op)) {
      // Read the target once, keep the old value for a postfix update, then
      // add/subtract one and write it back. The expression yields the old
      // value for `x++` and the new one for `++x`.
      int result = -1;
      if (assign.postfix) result = allocReg();
      int current = allocReg();
      readTarget(current);
      if (assign.postfix) emit(OpCode::MOVE, result, current);
      int one = allocReg();
      emit(OpCode::LOADK, one, addConstant(Value(static_cast<std::int64_t>(1))));
      emit(assign.op == Tok::PlusPlus ? OpCode::ADD : OpCode::SUB, current, current, one);
      freeReg();
      writeTarget(current);
      if (!assign.postfix) return current;
      freeReg();
      return result;
    }

    // `&&=`, `||=` and `??=`: the target is read once and written back only
    // when the operator does not short-circuit (see compileLogicalAssign).
    if (isLogicalAssignOp(assign.op)) {
      int current = allocReg();
      readTarget(current);
      // The result is either the old value or the right-hand side, so the
      // narrowed alternative no longer holds.
      if (isLocal) {
        narrowing_.locals.erase(local.slot);
      } else if (upvalueSlot < 0) {
        narrowing_.globals.erase(name);
      }
      return compileLogicalAssign(assign, current, [&] { writeTarget(current); });
    }

    OpCode op;
    if (!compoundOpCode(assign.op, op)) {
      fail("unsupported compound assignment operator", assign.opLine, assign.opCol);
    }

    // `x += y` can change the alternative (`s += 1` stays a string, `n += 1.5`
    // becomes a double), so the narrowed type is dropped.
    if (isLocal) {
      narrowing_.locals.erase(local.slot);
    } else if (upvalueSlot < 0) {
      narrowing_.globals.erase(name);
    }

    int current = allocReg();
    readTarget(current);
    int right = compileExpr(*assign.value);
    emit(op, current, current, right);
    freeReg();

    writeTarget(current);
    return current;
  }

  // Indexed and member assignment share the same shape: evaluate the receiver
  // and key once, then either store the value or read/operate/store for a
  // compound operator. The receiver register becomes the result so the
  // register stack stays balanced for the enclosing expression.
  int object = 0;
  int key = 0;
  if (const auto* index = std::get_if<IndexExpr>(&assign.target->node)) {
    checkFutureAccess(*index->object, assign.target->line, assign.target->col);
    object = compileExpr(*index->object);
    key = compileExpr(*index->index);
  } else if (const auto* member = std::get_if<MemberExpr>(&assign.target->node)) {
    checkFutureAccess(*member->object, assign.target->line, assign.target->col);
    checkFieldAssign(*member, assign);
    // A compound assignment reads the member first; record the name for the
    // WASM backend's method reachability analysis (PHASE 9.4).
    bc_.usedMethods.push_back(member->name);
    object = compileExpr(*member->object);
    key = -addString(member->name) - 1;  // constant member name
  } else {
    fail("invalid assignment target", line, col);
  }

  if (assign.op == Tok::Eq) {
    int value = compileExpr(*assign.value);
    emit(OpCode::SETTABLE, value, object, key);
    emit(OpCode::MOVE, object, value);
    freeReg(nextReg_ - object - 1);
    return object;
  }

  if (isUpdateOp(assign.op)) {
    // The receiver and key were evaluated once above. Read the element once,
    // preserve the old value for a postfix update, then store the new one.
    int result = -1;
    if (assign.postfix) result = allocReg();
    int current = allocReg();
    emit(OpCode::GETTABLE, current, object, key);
    if (assign.postfix) emit(OpCode::MOVE, result, current);
    int one = allocReg();
    emit(OpCode::LOADK, one, addConstant(Value(static_cast<std::int64_t>(1))));
    emit(assign.op == Tok::PlusPlus ? OpCode::ADD : OpCode::SUB, current, current, one);
    freeReg();
    emit(OpCode::SETTABLE, current, object, key);
    emit(OpCode::MOVE, object, assign.postfix ? result : current);
    freeReg(nextReg_ - object - 1);
    return object;
  }

  // `a[k] &&= v`, `a.k ||= v`, `a[k] ??= v`: read the element once, then
  // short-circuit. The receiver and key are already in `object`/`key`, so the
  // write-back is a SETTABLE of the same target.
  if (isLogicalAssignOp(assign.op)) {
    int current = allocReg();
    emit(OpCode::GETTABLE, current, object, key);
    int result = compileLogicalAssign(assign, current, [&] {
      emit(OpCode::SETTABLE, current, object, key);
    });
    emit(OpCode::MOVE, object, result);
    freeReg(nextReg_ - object - 1);
    return object;
  }

  OpCode op;
  if (!compoundOpCode(assign.op, op)) {
    fail("unsupported compound assignment operator", assign.opLine, assign.opCol);
  }

  int current = allocReg();
  emit(OpCode::GETTABLE, current, object, key);
  int right = compileExpr(*assign.value);
  emit(op, current, current, right);
  freeReg();
  emit(OpCode::SETTABLE, current, object, key);
  emit(OpCode::MOVE, object, current);
  freeReg(nextReg_ - object - 1);
  return object;
}

int Compiler::compileLogicalAssign(const AssignExpr& assign, int targetReg,
                                   const std::function<void()>& store) {
  // `targetReg` holds the target's current value. The test matches the plain
  // binary operator: `&&=` and `||=` test truthiness (like `&&`/`||`), `??=`
  // tests only nil (like `??`). On short-circuit the write-back is skipped and
  // the expression yields the value already read; otherwise the right-hand
  // side is evaluated into `targetReg` and written back once.
  //
  // `store` emits the write-back, so a variable target stores to its local,
  // upvalue or global slot and an index/member target emits SETTABLE.
  int skipJump;
  if (assign.op == Tok::QuestionQuestionEq) {
    int nilReg = allocReg();
    emit(OpCode::LOADK, nilReg, addConstant(Value()));
    int isNotNil = allocReg();
    emit(OpCode::NEQ, isNotNil, targetReg, nilReg);
    skipJump = emitJump(OpCode::JMP_IF_TRUE, isNotNil);
    freeReg(2);
  } else {
    skipJump = emitJump(assign.op == Tok::AmpAmpEq ? OpCode::JMP_IF_FALSE : OpCode::JMP_IF_TRUE,
                        targetReg);
  }

  int right = compileExpr(*assign.value);
  emit(OpCode::MOVE, targetReg, right);
  freeReg();
  store();
  patchJump(skipJump, currentOffset());
  return targetReg;
}

int Compiler::compileTernary(const TernaryExpr& ternary) {
  int result = compileExpr(*ternary.condition);
  int elseJump = emitJump(OpCode::JMP_IF_FALSE, result);

  int thenReg = compileExpr(*ternary.thenExpr);
  emit(OpCode::MOVE, result, thenReg);
  freeReg();

  int endJump = emitJump(OpCode::JMP);
  patchJump(elseJump, currentOffset());

  int elseReg = compileExpr(*ternary.elseExpr);
  emit(OpCode::MOVE, result, elseReg);
  freeReg();

  patchJump(endJump, currentOffset());
  return result;
}

int Compiler::compileTry(const TryExpr& node, int line, int col) {
  // `try` propagates by returning the error from the enclosing function, so it
  // obeys the same rules as `return`: it needs a function to return from, and
  // it is rejected inside a `defer` block (the deferred body is inlined at the
  // scope exit, so returning from it could re-enter the teardown).
  if (!inFunction_) fail("'try' outside of a function", line, col);
  if (!deferStack_.empty()) {
    fail("'try' is not allowed inside a 'defer' block", line, col);
  }

  int result = compileExpr(*node.operand);
  int failed = compileHelperCall("$isError", {result}, line, col);
  // On success the operand is already in `result` and the jump skips the
  // propagation, so a `try` costs one call and one conditional jump.
  int skip = emitJump(OpCode::JMP_IF_FALSE, failed);
  freeReg();  // the helper's result register
  // Leaving the function exits every scope in it, so every deferred block runs
  // (LIFO) before the RETURN, exactly as for an explicit `return`.
  emitDeferredBlocks(1);
  // The error path leaves an async step too, so it must return the scheduler
  // status rather than the raw value (PHASE 11.2.3).
  int status = currentAsyncBody_ ? compileMakeStatus("done", result, line, col) : result;
  emit(OpCode::RETURN, status);
  patchJump(skip, currentOffset());
  lastWasConditionalReturn_ = true;
  return result;
}

int Compiler::compileCatch(const CatchExpr& node, int line, int col) {
  int result = compileExpr(*node.operand);
  int failed = compileHelperCall("$isError", {result}, line, col);
  // The fallback is compiled only into the failure branch; on success the jump
  // skips it and `result` (already the operand) is returned.
  int skip = emitJump(OpCode::JMP_IF_FALSE, failed);
  int fallback = compileExpr(*node.fallback);
  emit(OpCode::MOVE, result, fallback);
  freeReg();  // the fallback register
  freeReg();  // the helper's result register
  patchJump(skip, currentOffset());
  return result;
}

int Compiler::compileHelperCall(const std::string& helper, const std::vector<int>& args,
                                int line, int col) {
  // Hidden helper names contain `$`, which the lexer never accepts in an
  // identifier, so user code cannot shadow them. They are registered by the
  // standard library (`registerBuiltins`) together with `print` and friends.
  int callee = allocReg();
  emit(OpCode::GETGLOBAL, callee, addString(helper));
  for (int source : args) {
    int argument = allocReg();
    emit(OpCode::MOVE, argument, source);
  }
  currentLine_ = line;
  currentCol_ = col;
  emit(OpCode::CALL, callee, static_cast<int>(args.size()));
  freeReg(static_cast<int>(args.size()));
  return callee;
}

int Compiler::compileToString(int source, int line, int col) {
  return compileHelperCall("$str", {source}, line, col);
}

int Compiler::compileArray(const ArrayExpr& array) {
  int table = allocReg();
  emit(OpCode::NEWTABLE, table, static_cast<int>(array.elements.size()), 0);
  for (size_t i = 0; i < array.elements.size(); ++i) {
    int index = allocReg();
    emit(OpCode::LOADK, index, addConstant(Value(static_cast<int64_t>(i))));
    int value = compileExpr(*array.elements[i]);
    emit(OpCode::SETTABLE, value, table, index);
    freeReg(nextReg_ - index);
  }
  return table;
}

int Compiler::compileMap(const MapExpr& map) {
  int table = allocReg();
  // `b` is the entry count: a capacity hint the VM and WebAssembly ignore and
  // the AOT backend uses to allocate the entry block once.
  emit(OpCode::NEWTABLE, table, static_cast<int>(map.entries.size()), 1);
  for (const MapEntry& entry : map.entries) {
    int key;
    if (entry.keyExpr) {
      // Computed keys use the language's canonical string form, exactly like
      // the interpreter (`Value::toString`).
      int rawKey = compileExpr(*entry.keyExpr);
      key = compileToString(rawKey, entry.keyExpr->line, entry.keyExpr->col);
    } else {
      key = -addString(entry.literalKey) - 1;
    }
    int value = compileExpr(*entry.value);
    emit(OpCode::SETTABLE, value, table, key);
    freeReg(nextReg_ - table - 1);
  }
  return table;
}

// `Point { x: 1, y: 2 }` (PHASE 6.5). A struct value is a plain map at runtime,
// so the literal lowers to the same NEWTABLE/SETTABLE sequence as a map literal
// and adds no opcode. Before lowering, the fields are checked against the
// declaration: an unknown field is a typo, and a missing field would leave the
// map without a key the declaration promises. Field types are checked with the
// same `checkAssignable` rule as every other annotation.
int Compiler::compileStructLiteral(const StructLitExpr& literal, int line, int col) {
  auto found = structDefs_.find(literal.typeName);
  if (found == structDefs_.end()) {
    fail("unknown struct '" + literal.typeName + "'", line, col);
  }
  const std::vector<StructField>& fields = found->second;

  // Every declared field must appear exactly once in the literal. The parser
  // already rejected duplicates, so this only has to catch missing and unknown
  // names.
  std::unordered_map<std::string, const StructLitEntry*> provided;
  for (const StructLitEntry& entry : literal.entries) {
    const StructField* declared = nullptr;
    for (const StructField& field : fields) {
      if (field.name == entry.name) {
        declared = &field;
        break;
      }
    }
    if (declared == nullptr) {
      fail("unknown field '" + entry.name + "' in struct '" + literal.typeName + "'", line, col);
    }
    provided[entry.name] = &entry;
  }
  for (const StructField& field : fields) {
    if (provided.find(field.name) == provided.end()) {
      fail("missing field '" + field.name + "' in struct '" + literal.typeName + "'", line, col);
    }
  }

  // Resolve the generic arguments of `Box<int> { ... }` (post-1.0 generics). An explicit
  // list is used as written; otherwise each field value contributes to the
  // inference (`Box { value: 1 }` gives `Box<int>`). The value itself stays a
  // plain map: the arguments are erased after this check.
  TypeBindings bindings;
  auto typeParams = structTypeParams_.find(literal.typeName);
  const bool generic = typeParams != structTypeParams_.end() && !typeParams->second.empty();
  if (!literal.typeArgs.empty()) {
    if (!generic) {
      fail("struct '" + literal.typeName + "' is not generic; remove the type arguments", line,
           col);
    }
    if (literal.typeArgs.size() != typeParams->second.size()) {
      fail("struct '" + literal.typeName + "' expects " +
               std::to_string(typeParams->second.size()) + " type argument" +
               (typeParams->second.size() == 1 ? "" : "s") + ", got " +
               std::to_string(literal.typeArgs.size()),
           line, col);
    }
    for (std::size_t i = 0; i < typeParams->second.size(); ++i) {
      bindings[typeParams->second[i]] = literal.typeArgs[i];
    }
  } else if (generic) {
    for (const StructField& field : fields) {
      if (!field.type.isPresent()) continue;
      auto entry = provided.find(field.name);
      if (entry == provided.end()) continue;
      if (!unifyType(field.type, inferExprType(*entry->second->value), typeParams->second,
                     bindings)) {
        fail("cannot infer the type arguments of struct '" + literal.typeName +
                 "': the fields disagree; write them explicitly",
             line, col);
      }
    }
    for (const std::string& param : typeParams->second) {
      if (bindings.find(param) == bindings.end()) {
        fail("cannot infer type parameter '" + param + "' of struct '" + literal.typeName +
                 "'; write '" + literal.typeName + "<...> { ... }' explicitly",
             line, col);
      }
    }
  }

  // Lower to a map whose entries follow the *declaration* order, not the
  // literal's order, so every value of the struct has the same runtime table
  // shape. Each value is checked against its field's annotation when it has
  // one.
  int table = allocReg();
  emit(OpCode::NEWTABLE, table, static_cast<int>(fields.size()), 1);
  for (const StructField& field : fields) {
    const StructLitEntry& entry = *provided[field.name];
    // The key is interned before the value, matching `compileMap`, so a struct
    // literal is byte-identical to the map literal it lowers to.
    int key = -addString(field.name) - 1;
    int value = compileExpr(*entry.value);
    TypeRef fieldType = substituteType(field.type, bindings);
    if (fieldType.isPresent()) {
      TypeRef valueType = inferExprType(*entry.value);
      checkAssignable(valueType, fieldType, "field '" + field.name + "'", entry.value->line,
                      entry.value->col);
    }
    emit(OpCode::SETTABLE, value, table, key);
    freeReg(nextReg_ - table - 1);
  }
  return table;
}

int Compiler::compileRange(const RangeExpr& range, int line, int col) {
  int start = compileExpr(*range.start);
  int end = compileExpr(*range.end);
  int inclusive = allocReg();
  emit(OpCode::LOADK, inclusive, addConstant(Value(range.inclusive)));
  int result = compileHelperCall("$range", {start, end, inclusive}, line, col);
  emit(OpCode::MOVE, start, result);
  freeReg(nextReg_ - start - 1);
  return start;
}

int Compiler::compileSlice(const SliceExpr& slice, int line, int col) {
  int object = compileExpr(*slice.object);
  // An omitted bound is passed as nil; the `$slice` helper treats nil as
  // "from the start" / "to the end" / "step 1", so the helper has one fixed
  // arity.
  auto operand = [&](const ExprPtr& expr) -> int {
    if (expr) return compileExpr(*expr);
    int reg = allocReg();
    emit(OpCode::LOADK, reg, addConstant(Value()));
    return reg;
  };
  int start = operand(slice.start);
  int end = operand(slice.end);
  int step = operand(slice.step);
  int result = compileHelperCall("$slice", {object, start, end, step}, line, col);
  emit(OpCode::MOVE, object, result);
  freeReg(nextReg_ - object - 1);
  return object;
}

// ------------------------------------------------------------------- boxes

int Compiler::emitZeroReg() {
  int reg = allocReg();
  emit(OpCode::LOADK, reg, addConstant(Value(static_cast<std::int64_t>(0))));
  return reg;
}

int Compiler::emitBoxNew(int value, int line, int col) {
  currentLine_ = line;
  currentCol_ = col;
  int box = allocReg();
  emit(OpCode::NEWTABLE, box, 1, 0);
  int zero = emitZeroReg();
  emit(OpCode::SETTABLE, value, box, zero);
  freeReg();
  return box;
}

void Compiler::emitBoxedLocalWrite(int slot, int value, int line, int col) {
  currentLine_ = line;
  currentCol_ = col;
  int box = allocReg();
  emit(OpCode::GETLOCAL, box, slot);
  int zero = emitZeroReg();
  emit(OpCode::SETTABLE, value, box, zero);
  freeReg(2);
}

void Compiler::emitBoxedUpvalueWrite(int index, int value, int line, int col) {
  currentLine_ = line;
  currentCol_ = col;
  int box = allocReg();
  emit(OpCode::GETUPVAL, box, index);
  int zero = emitZeroReg();
  emit(OpCode::SETTABLE, value, box, zero);
  freeReg(2);
}

int Compiler::asyncFrameSlot(int line, int col) {
  LocalVar local;
  if (!resolveLocal("$frame", local)) {
    fail("internal compiler error: async step has no $frame", line, col);
  }
  return local.slot;
}

// Builds the status map a generated async step returns to the scheduler
// (PHASE 11.2.2). It is an ordinary map, so the VM, AOT and WASM share it.
int Compiler::compileMakeStatus(const std::string& kind, int value, int line, int col) {
  currentLine_ = line;
  currentCol_ = col;
  int map = allocReg();
  emit(OpCode::NEWTABLE, map, 0, 1);
  int kindReg = allocReg();
  emit(OpCode::LOADK, kindReg, addConstant(Value(kind)));
  emit(OpCode::SETTABLE, kindReg, map, -addString("kind") - 1);
  freeReg();
  emit(OpCode::SETTABLE, value, map, -addString("value") - 1);
  return map;
}

// `await expr` (PHASE 11.1/11.2.2/11.2.3): read the future's state and yield
// its payload, or raise the carried error. At the top level a pending future
// is handed to the scheduler, which runs ready tasks until the future settles
// (the chunk is not a task, so it cannot suspend). Inside an async body that
// can suspend, the pending path spills the frame and returns a `suspended`
// status; the dispatch resumes it with the settled value. Every path is an
// existing opcode or a helper call, so the three engines behave identically.
int Compiler::compileAwait(const AwaitExpr& awaited, int line, int col) {
  TypeRef operandType = inferExprType(*awaited.operand);
  if (operandType.isPresent() && operandType.name != "Future" && operandType.name != "any") {
    fail("'await' expects a Future, found '" + describeType(operandType) + "'", line, col);
  }
  currentLine_ = line;
  currentCol_ = col;
  int future = compileExpr(*awaited.operand);
  compileHelperCall(kAsyncAwaited, {future}, line, col);
  // The operand's own register is the result, like `a!!`: the caller (a call
  // argument list, an assignment) expects the expression to leave its value in
  // the register it reserved, and reusing it keeps the arguments contiguous.

  if (currentAsyncBody_) {
    int state = allocReg();
    int fulfilled = allocReg();
    emit(OpCode::LOADK, fulfilled, addConstant(Value("fulfilled")));
    int isFulfilled = allocReg();
    int rejected = allocReg();
    emit(OpCode::LOADK, rejected, addConstant(Value("rejected")));
    int isRejected = allocReg();
    emit(OpCode::GETTABLE, state, future, -addString("$state") - 1);
    emit(OpCode::EQ, isFulfilled, state, fulfilled);
    emit(OpCode::EQ, isRejected, state, rejected);
    int toFulfilled = emitJump(OpCode::JMP_IF_TRUE, isFulfilled);
    int toRejected = emitJump(OpCode::JMP_IF_TRUE, isRejected);
    int point = emitSuspend(future, future, false, line, col);
    patchJump(toFulfilled, currentOffset());
    // The map is dead on this path after the read, so the payload replaces it
    // in place; the rejected path below still sees the map.
    emit(OpCode::GETTABLE, future, future, -addString("$value") - 1);
    int endJump = emitJump(OpCode::JMP);
    patchJump(toRejected, currentOffset());
    int error = allocReg();
    emit(OpCode::GETTABLE, error, future, -addString("$error") - 1);
    emit(OpCode::LOADK, future, addConstant(Value()));
    compileHelperCall("panic", {error}, line, col);
    freeReg();
    const int end = currentOffset();
    patchJump(endJump, end);
    suspendPoints_[static_cast<size_t>(point)].resumeOffset = end;
    freeReg(nextReg_ - future - 1);
    return future;
  }

  int state = allocReg();
  int fulfilled = allocReg();
  emit(OpCode::LOADK, fulfilled, addConstant(Value("fulfilled")));
  int isFulfilled = allocReg();
  int rejected = allocReg();
  emit(OpCode::LOADK, rejected, addConstant(Value("rejected")));
  int isRejected = allocReg();
  const int stateStart = currentOffset();
  emit(OpCode::GETTABLE, state, future, -addString("$state") - 1);
  emit(OpCode::EQ, isFulfilled, state, fulfilled);
  emit(OpCode::EQ, isRejected, state, rejected);
  int checkRejected = emitJump(OpCode::JMP_IF_FALSE, isFulfilled);
  // The map is dead on this path after the read, so the payload replaces it in
  // place; the rejected path below still sees the map.
  emit(OpCode::GETTABLE, future, future, -addString("$value") - 1);
  int endJump = emitJump(OpCode::JMP);
  patchJump(checkRejected, currentOffset());
  int pending = emitJump(OpCode::JMP_IF_FALSE, isRejected);
  int error = allocReg();
  emit(OpCode::GETTABLE, error, future, -addString("$error") - 1);
  emit(OpCode::LOADK, future, addConstant(Value()));
  compileHelperCall("panic", {error}, line, col);
  patchJump(pending, currentOffset());
  compileHelperCall(kAsyncAwait, {future}, line, col);
  int resume = emitJump(OpCode::JMP);
  patchJump(resume, stateStart);
  patchJump(endJump, currentOffset());
  freeReg(nextReg_ - future - 1);
  return future;
}

// Emits the suspend path of an `await`/`yield` (PHASE 11.2.3). The frame is a
// map: `regs` and `locals` carry the live registers and the boxed locals, `pc`
// names the resume point, and `awaiting` is the future a `suspended` task waits
// on. `resultReg` is the register the dispatch fills with the settled value (or
// nil for a `yield`). Returns the index of the recorded suspension point.
int Compiler::emitSuspend(int futureReg, int resultReg, bool isYield, int line, int col) {
  const int frameReg = asyncScratchBase_ + 0;
  const int arrReg = asyncScratchBase_ + 1;
  const int idxReg = asyncScratchBase_ + 2;
  const int tmpReg = asyncScratchBase_ + 3;
  const int frameSlot = asyncFrameSlot(line, col);

  AsyncSuspendPoint point;
  point.resumeId = static_cast<int>(suspendPoints_.size()) + 1;
  point.resultReg = resultReg;
  point.regCount = nextReg_;
  point.localCount = nextLocal_;
  point.isYield = isYield;
  point.line = line;
  point.col = col;

  currentLine_ = line;
  currentCol_ = col;
  emit(OpCode::GETLOCAL, frameReg, frameSlot);

  // The body's temporaries live above the scratch window, so the window itself
  // is never part of the saved state. The arrays are dense: `regs[j]` is the
  // j-th live temporary (register `base + kAsyncScratchCount + j`) and
  // `locals[j]` is local `j + 1`. Building them from index 0 grows the array,
  // which is the only way `SETTABLE` appends.
  emit(OpCode::NEWTABLE, arrReg, 0, 0);
  for (int i = asyncScratchBase_ + kAsyncScratchCount, j = 0; i < point.regCount; ++i, ++j) {
    emit(OpCode::LOADK, idxReg, addConstant(Value(static_cast<std::int64_t>(j))));
    emit(OpCode::SETTABLE, i, arrReg, idxReg);
  }
  emit(OpCode::SETTABLE, arrReg, frameReg, -addString("regs") - 1);

  // Local 0 is the step's `$frame` parameter, rebound on every call.
  emit(OpCode::NEWTABLE, arrReg, 0, 0);
  for (int i = 1, j = 0; i < point.localCount; ++i, ++j) {
    emit(OpCode::LOADK, idxReg, addConstant(Value(static_cast<std::int64_t>(j))));
    emit(OpCode::GETLOCAL, tmpReg, i);
    emit(OpCode::SETTABLE, tmpReg, arrReg, idxReg);
  }
  emit(OpCode::SETTABLE, arrReg, frameReg, -addString("locals") - 1);

  emit(OpCode::LOADK, tmpReg, addConstant(Value(static_cast<std::int64_t>(point.resumeId))));
  emit(OpCode::SETTABLE, tmpReg, frameReg, -addString("pc") - 1);
  if (!isYield) {
    emit(OpCode::SETTABLE, futureReg, frameReg, -addString("awaiting") - 1);
  }

  int map = allocReg();
  emit(OpCode::NEWTABLE, map, 0, 1);
  int kind = allocReg();
  emit(OpCode::LOADK, kind, addConstant(Value(isYield ? "yielded" : "suspended")));
  emit(OpCode::SETTABLE, kind, map, -addString("kind") - 1);
  if (!isYield) {
    emit(OpCode::SETTABLE, futureReg, map, -addString("future") - 1);
  }
  freeReg();
  emit(OpCode::RETURN, map);
  freeReg();

  point.resumeOffset = currentOffset();
  suspendPoints_.push_back(point);
  return static_cast<int>(suspendPoints_.size()) - 1;
}

// Emits the `pc` dispatch of a suspended step (PHASE 11.2.3). The dispatch
// restores the spilled registers and boxed locals, writes the settled value
// into the await's result register, and jumps to the resume offset. A `yield`
// resumes with nil.
void Compiler::emitAsyncDispatch(int line, int col) {
  const int frameReg = asyncScratchBase_ + 0;
  const int pcReg = asyncScratchBase_ + 1;
  const int arrReg = asyncScratchBase_ + 2;
  const int idxReg = asyncScratchBase_ + 3;
  const int tmpReg = asyncScratchBase_ + 4;
  const int eqReg = asyncScratchBase_ + 5;
  const int stateReg = asyncScratchBase_ + 6;
  const int frameSlot = asyncFrameSlot(line, col);

  currentLine_ = line;
  currentCol_ = col;
  // The dispatch can call `panic`; keep its temporaries above the scratch
  // window, which the restore loop uses.
  nextReg_ = asyncScratchBase_ + kAsyncScratchCount;
  if (maxReg_ < nextReg_) maxReg_ = nextReg_;

  emit(OpCode::GETLOCAL, frameReg, frameSlot);
  emit(OpCode::GETTABLE, pcReg, frameReg, -addString("pc") - 1);
  emit(OpCode::LOADK, tmpReg, addConstant(Value(static_cast<std::int64_t>(0))));
  emit(OpCode::EQ, eqReg, pcReg, tmpReg);
  int toBody = emitJump(OpCode::JMP_IF_TRUE, eqReg);
  patchJump(toBody, asyncBodyStart_);

  for (const AsyncSuspendPoint& point : suspendPoints_) {
    emit(OpCode::LOADK, tmpReg, addConstant(Value(static_cast<std::int64_t>(point.resumeId))));
    emit(OpCode::EQ, eqReg, pcReg, tmpReg);
    int skip = emitJump(OpCode::JMP_IF_FALSE, eqReg);

    emit(OpCode::GETTABLE, arrReg, frameReg, -addString("regs") - 1);
    for (int i = asyncScratchBase_ + kAsyncScratchCount, j = 0; i < point.regCount; ++i, ++j) {
      emit(OpCode::LOADK, idxReg, addConstant(Value(static_cast<std::int64_t>(j))));
      emit(OpCode::GETTABLE, i, arrReg, idxReg);
    }
    emit(OpCode::GETTABLE, arrReg, frameReg, -addString("locals") - 1);
    for (int i = 1, j = 0; i < point.localCount; ++i, ++j) {
      emit(OpCode::LOADK, idxReg, addConstant(Value(static_cast<std::int64_t>(j))));
      emit(OpCode::GETTABLE, tmpReg, arrReg, idxReg);
      emit(OpCode::DECLLOCAL, tmpReg, i);
    }

    if (point.isYield) {
      emit(OpCode::LOADK, point.resultReg, addConstant(Value()));
    } else {
      emit(OpCode::GETTABLE, tmpReg, frameReg, -addString("awaiting") - 1);
      emit(OpCode::GETTABLE, stateReg, tmpReg, -addString("$state") - 1);
      emit(OpCode::LOADK, eqReg, addConstant(Value("fulfilled")));
      emit(OpCode::EQ, eqReg, stateReg, eqReg);
      int rejected = emitJump(OpCode::JMP_IF_FALSE, eqReg);
      emit(OpCode::GETTABLE, point.resultReg, tmpReg, -addString("$value") - 1);
      int done = emitJump(OpCode::JMP);
      patchJump(rejected, currentOffset());
      int error = allocReg();
      emit(OpCode::GETTABLE, error, tmpReg, -addString("$error") - 1);
      compileHelperCall("panic", {error}, point.line, point.col);
      freeReg(2);
      patchJump(done, currentOffset());
    }

    int jump = emitJump(OpCode::JMP);
    patchJump(jump, point.resumeOffset);
    patchJump(skip, currentOffset());
  }

  // The factory seeds `pc` with 0, so this only catches a corrupted frame.
  int fallback = emitJump(OpCode::JMP);
  patchJump(fallback, asyncBodyStart_);
}

int Compiler::compileInterpolation(const InterpExpr& interpolation, int /*line*/, int /*col*/) {
  int result = allocReg();
  emit(OpCode::LOADK, result, addConstant(Value(std::string())));
  for (const InterpPart& part : interpolation.parts) {
    int text;
    if (part.isText()) {
      text = allocReg();
      emit(OpCode::LOADK, text, addConstant(Value(part.text())));
    } else {
      int value = compileExpr(*part.expr());
      text = compileToString(value, part.expr()->line, part.expr()->col);
    }
    emit(OpCode::ADD, result, result, text);
    freeReg(nextReg_ - result - 1);
  }
  return result;
}

int Compiler::compileExpr(const Expr& expr) {
  DepthGuard guard(*this);
  currentLine_ = expr.line;
  currentCol_ = expr.col;
  return std::visit(
      Overloaded{
          [&](const LiteralExpr& literal) -> int {
            const Value& value = literal.value;
            // Every literal, including nil/booleans/strings, lives in the same
            // tagged pool; `LOADK` uses the value's type at runtime.
            if (value.isNil() || value.isBool() || value.isNumber() || value.isStr()) {
              int reg = allocReg();
              emit(OpCode::LOADK, reg, addConstant(value));
              return reg;
            }
            fail("unsupported literal in the bytecode compiler", expr.line, expr.col);
          },
          [&](const InterpExpr& interpolation) -> int {
            return compileInterpolation(interpolation, expr.line, expr.col);
          },
          [&](const VariableExpr& variable) -> int {
            return compileVariable(variable.name, expr.line, expr.col);
          },
          [&](const ArrayExpr& array) -> int { return compileArray(array); },
          [&](const MapExpr& map) -> int { return compileMap(map); },
          [&](const StructLitExpr& literal) -> int {
            return compileStructLiteral(literal, expr.line, expr.col);
          },
          [&](const UnaryExpr& unary) -> int {
            int operand = compileExpr(*unary.operand);
            if (unary.op == Tok::Plus) return operand;  // +x is x
            UnaryOp op;
            if (!unaryOpCode(unary.op, op)) {
              fail("unsupported unary operator", expr.line, expr.col);
            }
            // Point runtime errors at the operator, like the interpreter.
            currentLine_ = expr.line;
            currentCol_ = expr.col;
            emit(OpCode::UNOP, operand, operand, static_cast<int>(op));
            return operand;
          },
          [&](const BinaryExpr& binary) -> int {
            // Short circuit: the right-hand side is not evaluated unless needed.
            if (binary.op == Tok::AmpAmp || binary.op == Tok::PipePipe) {
              int left = compileExpr(*binary.lhs);
              int endJump = emitJump(binary.op == Tok::AmpAmp ? OpCode::JMP_IF_FALSE
                                                              : OpCode::JMP_IF_TRUE,
                                     left);
              int right = compileExpr(*binary.rhs);
              emit(OpCode::MOVE, left, right);
              freeReg();
              patchJump(endJump, currentOffset());
              return left;
            }

            // `a ?? b` (PHASE 6.5): yields `a` unless it is nil, in which case
            // it evaluates `b`. The test is an explicit `== nil` (not
            // truthiness) so `0`, `false` and `""` are kept, and the right-hand
            // side is skipped entirely when `a` is not nil.
            if (binary.op == Tok::QuestionQuestion) {
              int left = compileExpr(*binary.lhs);
              int nilReg = allocReg();
              emit(OpCode::LOADK, nilReg, addConstant(Value()));
              int isNil = allocReg();
              emit(OpCode::EQ, isNil, left, nilReg);
              int endJump = emitJump(OpCode::JMP_IF_FALSE, isNil);
              int right = compileExpr(*binary.rhs);
              emit(OpCode::MOVE, left, right);
              patchJump(endJump, currentOffset());
              freeReg(nextReg_ - left - 1);
              return left;
            }

            if (binary.op == Tok::In) {
              int left = compileExpr(*binary.lhs);
              int right = compileExpr(*binary.rhs);
              currentLine_ = binary.opLine;
              currentCol_ = binary.opCol;
              emit(OpCode::IN, left, left, right);
              freeReg();
              return left;
            }

            OpCode op;
            if (!binaryOpCode(binary.op, op)) {
              fail("binary operator '" + opName(binary.op) +
                       "' is not supported by the bytecode compiler yet (Phase 6)",
                   binary.opLine, binary.opCol);
            }

            // The left operand is compiled and its register is reused as the
            // destination; the right one is a temporary freed afterwards.
            int left = compileExpr(*binary.lhs);
            int right = compileExpr(*binary.rhs);
            // Point runtime errors at the operator, like the interpreter.
            currentLine_ = binary.opLine;
            currentCol_ = binary.opCol;
            emit(op, left, left, right);
            freeReg();
            return left;
          },
          [&](const AssignExpr& assign) -> int {
            return compileAssign(assign, expr.line, expr.col);
          },
          [&](const CallExpr& call) -> int { return compileCall(call, expr.line, expr.col); },
          [&](const LambdaExpr& lambda) -> int {
            return compileLambda(lambda, expr.line, expr.col);
          },
          [&](const TernaryExpr& ternary) -> int { return compileTernary(ternary); },
          [&](const MatchExpr& match) -> int { return compileMatchExpr(match); },
          [&](const IndexExpr& index) -> int {
            checkFutureAccess(*index.object, expr.line, expr.col);
            int object = compileExpr(*index.object);
            int key = compileExpr(*index.index);
            emit(OpCode::GETTABLE, object, object, key);
            freeReg();
            return object;
          },
          [&](const SliceExpr& slice) -> int {
            checkFutureAccess(*slice.object, expr.line, expr.col);
            return compileSlice(slice, expr.line, expr.col);
          },
          [&](const MemberExpr& member) -> int {
            // A Future exposes only the scheduler methods (`cancel`, `then`,
            // `catch`); the factory stores a bound closure for each, so the
            // method form works whatever the receiver's static type is.
            if (member.object && !isFutureMemberName(member.name)) {
              checkFutureAccess(*member.object, expr.line, expr.col);
            }
            // `Color.RED` and the imported `geom.Color.RED` (PHASE 6.9) are
            // compile-time constants, not table reads: emit a `LOADK` of the
            // folded integer. The parser rejects a binding with an enum name,
            // so a chain whose prefix is a registered enum is unambiguous.
            if (!member.safe) {
              std::string enumName;
              if (const EnumMember* entry = resolveEnumMemberPath(member, enumName)) {
                int reg = allocReg();
                emit(OpCode::LOADK, reg, addConstant(Value(entry->value)));
                return reg;
              }
              if (!enumName.empty()) {
                fail("enum '" + enumName + "' has no member '" + member.name + "'", expr.line,
                     expr.col);
              }
              // `Color` / `geom.Color` alone is a type, not a value. Report it
              // here rather than reading a nil entry from the module table.
              std::string root;
              std::vector<std::string> parts;
              if (flattenMemberPath(member, root, parts)) {
                std::string full = root;
                for (const std::string& part : parts) full += "." + part;
                if (isEnumTypeName(full)) {
                  fail("enum '" + full + "' is not a value; use '" + full + ".MEMBER'",
                       expr.line, expr.col);
                }
              }
            }
            // A qualified access to a module's native export (`std.math.pow`)
            // is a use of a host binding the AOT backend must resolve; record
            // it before emitting the member read (PHASE 7f.2). When the member
            // is the callee of the call being compiled, pass the call so a
            // qualified call is checked against the export's signature.
            const bool isCallCallee = callCalleeMember_ == &member;
            recordModuleNativeUse(member, isCallCallee ? &callCalleeArgs_ : nullptr, expr.line,
                                  expr.col);
            // A static member read is the only way the WASM backend can see a
            // bound method at compile time; record the name so it can emit
            // just the helpers the program can reach (PHASE 9.4).
            bc_.usedMethods.push_back(member.name);
            int object = compileExpr(*member.object);
            if (!member.safe) {
              int key = -addString(member.name) - 1;
              emit(OpCode::GETTABLE, object, object, key);
              return object;
            }
            // `a?.b` (PHASE 6.5): when `a` is nil the member is not looked up
            // and the result is nil (the register already holds nil). The guard
            // is an explicit `== nil`, so a non-nil object such as `0` or `""`
            // is still dereferenced.
            int nilReg = allocReg();
            emit(OpCode::LOADK, nilReg, addConstant(Value()));
            int isNil = allocReg();
            emit(OpCode::EQ, isNil, object, nilReg);
            int skip = emitJump(OpCode::JMP_IF_TRUE, isNil);
            int key = -addString(member.name) - 1;
            emit(OpCode::GETTABLE, object, object, key);
            patchJump(skip, currentOffset());
            freeReg(nextReg_ - object - 1);
            return object;
          },
          [&](const NonNullExpr& assertion) -> int {
            // `a!!` (PHASE 6.5): the `$nonNull` helper raises when the operand
            // is nil and returns it otherwise. Lowered as a call, so no opcode
            // is added to the budget.
            int operand = compileExpr(*assertion.operand);
            int result = compileHelperCall("$nonNull", {operand}, expr.line, expr.col);
            emit(OpCode::MOVE, operand, result);
            freeReg(nextReg_ - operand - 1);
            return operand;
          },
          [&](const AwaitExpr& awaited) -> int {
            return compileAwait(awaited, expr.line, expr.col);
          },
          [&](const SpawnExpr& spawned) -> int {
            TypeRef operandType = inferExprType(*spawned.operand);
            if (operandType.isPresent() && operandType.name != "Future" &&
                operandType.name != "any") {
              fail("'spawn' expects a Future, found '" + describeType(operandType) + "'", expr.line,
                   expr.col);
            }
            int future = compileExpr(*spawned.operand);
            compileHelperCall(kAsyncSpawn, {future}, expr.line, expr.col);
            freeReg();
            return future;
          },
          [&](const YieldExpr&) -> int {
            if (currentAsyncBody_) {
              // A real yield: requeue the task and resume after the scheduler
              // runs the other ready tasks (PHASE 11.2.3).
              int result = allocReg();
              emitSuspend(-1, result, true, expr.line, expr.col);
              return result;
            }
            return compileHelperCall(kAsyncYield, {}, expr.line, expr.col);
          },
          [&](const RangeExpr& range) -> int { return compileRange(range, expr.line, expr.col); },
          [&](const TryExpr& node) -> int { return compileTry(node, expr.line, expr.col); },
          [&](const CatchExpr& node) -> int { return compileCatch(node, expr.line, expr.col); },
          [&](const auto&) -> int {
            fail("this expression is not supported by the bytecode compiler yet (Phase 6)",
                 expr.line, expr.col);
          },
      },
      expr.node);
}