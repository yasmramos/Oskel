#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "core/value.h"
#include "frontend/lexer.h"

struct Expr;
struct Stmt;
struct BlockStmt;
struct Pattern;

using ExprPtr = std::shared_ptr<Expr>;
using StmtPtr = std::shared_ptr<Stmt>;
using PatternPtr = std::shared_ptr<Pattern>;

// ------------------------------------------------------------- type annotations

/**
 * An optional type annotation (`int`, `string`, ...).
 *
 * The three spellings a type position accepts are mutually exclusive -- a plain
 * name, a union and a C callback signature -- so the payload is one `variant`
 * and never a bag of fields that a caller has to keep consistent. The plain
 * name is the `Named` alternative; a union keeps its primary and its
 * alternatives together; a callback keeps its parameter and return names
 * together. `nullable` (the trailing `?` of `string?`, PHASE 6.5) and the
 * generic arguments (`Box<int>`, PHASE 15) are modifiers a *named* type carries,
 * so they live on the side and are documented as such. An absent annotation is
 * the empty `variant`, which is why `TypeRef{}` is the spelling of "untyped".
 *
 * Types are a compile-time-only concept: they are validated and checked by the
 * parser and compiler, then erased. They never reach the bytecode, so the
 * register VM and the AOT backend see exactly the same instructions with or
 * without an annotation (DEVELOPMENT.md §3: the bytecode must stay low level).
 */
class TypeRef {
 public:
  /**
   * Union members (PHASE 6.7.4): the primary name and the alternatives that
   * follow it in `T | E | ...`. `nil` is not stored here; it folds into
   * `nullable`, so `int | string | nil` is the union `int | string` with
   * `nullable = true`.
   */
  struct Union {
    std::string primary;
    std::vector<std::string> alternatives;
  };

  /**
   * Callback signature (PHASE 6.6): the parameter and return type names of a C
   * function pointer. Only scalar FFI types are allowed (no nested callback, no
   * struct by value), so the signature is plain names, not a recursive
   * `TypeRef`.
   */
  struct Callback {
    std::vector<std::string> params;
    std::string returns;  // "void" for a callback that returns nothing
  };

  /// Which of the three spellings (or none) this annotation is.
  enum class Kind { Absent, Named, Union, Callback };

  TypeRef() = default;
  /// A plain type name, optionally nullable and/or carrying generic arguments.
  TypeRef(std::string name, bool nullable = false);
  TypeRef(std::string name, std::vector<TypeRef> typeArgs, bool nullable = false);

  /// `primary | alternatives...`, with `nil` already folded into `nullable`.
  static TypeRef unionOf(std::string primary, std::vector<std::string> alternatives,
                         bool nullable = false);
  /// `fn(params): returns`.
  static TypeRef callback(std::vector<std::string> params, std::string returns);

  Kind kind() const;
  bool isPresent() const { return kind() != Kind::Absent; }
  bool isCallback() const { return kind() == Kind::Callback; }
  bool isUnion() const { return kind() == Kind::Union; }
  bool isGeneric() const { return !typeArgs.empty(); }

  /// The name: the `Named` spelling, a union's primary, `"fn"` for a callback,
  /// and `""` for an absent annotation.
  const std::string& name() const;

  /// The union alternatives after the primary; empty for every other kind.
  const std::vector<std::string>& alternatives() const;

  /// A callback's parameter and return type names; empty for every other kind.
  const std::vector<std::string>& callbackParams() const;
  const std::string& callbackReturn() const;

  /**
   * Every member of the union, primary first. A non-union yields just the name.
   */
  std::vector<std::string> members() const {
    std::vector<std::string> all;
    all.reserve(1 + alternatives().size());
    all.push_back(name());
    all.insert(all.end(), alternatives().begin(), alternatives().end());
    return all;
  }

  /// The trailing `?`.
  bool nullable = false;
  /// The generic arguments of a named type (`Box<int>`); empty otherwise.
  std::vector<TypeRef> typeArgs = {};

 private:
  std::variant<std::monostate, std::string, Union, Callback> shape_;
};

inline TypeRef::TypeRef(std::string name, bool nullable) : nullable(nullable) {
  if (!name.empty()) shape_ = std::move(name);
}

inline TypeRef::TypeRef(std::string name, std::vector<TypeRef> typeArgs, bool nullable)
    : nullable(nullable), typeArgs(std::move(typeArgs)) {
  if (!name.empty()) shape_ = std::move(name);
}

inline TypeRef TypeRef::unionOf(std::string primary, std::vector<std::string> alternatives,
                                bool nullable) {
  // A union with no alternative is the plain type: the alternatives are what
  // makes it one, and a caller that filtered every member out must not end up
  // with a "union" of one.
  if (alternatives.empty()) return TypeRef(std::move(primary), nullable);
  TypeRef type;
  type.nullable = nullable;
  type.shape_ = Union{std::move(primary), std::move(alternatives)};
  return type;
}

inline TypeRef TypeRef::callback(std::vector<std::string> params, std::string returns) {
  TypeRef type;
  type.shape_ = Callback{std::move(params), std::move(returns)};
  return type;
}

inline TypeRef::Kind TypeRef::kind() const {
  switch (shape_.index()) {
    case 1:
      return Kind::Named;
    case 2:
      return Kind::Union;
    case 3:
      return Kind::Callback;
    default:
      return Kind::Absent;
  }
}

inline const std::string& TypeRef::name() const {
  static const std::string kAbsent;
  static const std::string kCallbackName = "fn";
  if (const auto* named = std::get_if<std::string>(&shape_)) return *named;
  if (const auto* uni = std::get_if<Union>(&shape_)) return uni->primary;
  if (std::holds_alternative<Callback>(shape_)) return kCallbackName;
  return kAbsent;
}

inline const std::vector<std::string>& TypeRef::alternatives() const {
  static const std::vector<std::string> kNone;
  if (const auto* uni = std::get_if<Union>(&shape_)) return uni->alternatives;
  return kNone;
}

inline const std::vector<std::string>& TypeRef::callbackParams() const {
  static const std::vector<std::string> kNone;
  if (const auto* fn = std::get_if<Callback>(&shape_)) return fn->params;
  return kNone;
}

inline const std::string& TypeRef::callbackReturn() const {
  static const std::string kNone;
  if (const auto* fn = std::get_if<Callback>(&shape_)) return fn->returns;
  return kNone;
}

/**
 * One function parameter: a name plus an optional type annotation
 * (`fn f(a: int, b) {}`).
 */
struct Param {
  std::string name;
  TypeRef type;
  /**
   * `rest...` (PHASE 6.5): a variadic parameter. It must be the last one, and
   * its `type` describes the *elements*, not the array; at run time `name`
   * binds an array holding every extra argument. A function has at most one.
   */
  bool variadic = false;
};

/**
 * A documentation comment (a block documentation comment or consecutive `///`
 * lines) attached to the declaration that follows it. `text` is normalized:
 * the comment markers and the per-line `*` gutter are stripped and the lines
 * are joined with `\n`. The body is Markdown, with JavaDoc-style tags
 * (`@param`, `@return`, ...) parsed by `oskeldoc`. Compile-time metadata only:
 * the bytecode never carries it.
 */
struct DocComment {
  std::string text;
  int line = 0;
  int col = 0;

  bool empty() const { return text.empty(); }
};

/**
 * The primitive type names accepted in an annotation. `any` opts out of
 * checking. `float` also accepts an int (numeric widening). `void` is a
 * return-only type (see `parseTypeAnnotation`). These names match
 * `Value::typeName()` so a runtime value and its annotation speak the same
 * vocabulary.
 */
inline bool isKnownTypeName(const std::string& name) {
  return name == "nil" || name == "bool" || name == "int" || name == "float" ||
         name == "double" || name == "string" || name == "error" || name == "array" ||
         name == "map" || name == "function" || name == "range" || name == "void" ||
         name == "any" || name == "Future" ||
         // FFI scalar vocabulary (PHASE 6.6, compile-time only): pointers and
         // fixed-width/unsigned integers, so a C signature can be spelled the
         // way C spells it (`native fn strlen(s: cstring): size_t;`). They are
         // erased before the bytecode; the runtime representation stays `int`
         // (pointers are opaque handles). The width/signedness is honoured by
         // the FFI marshalling, not by the VM.
         name == "ptr" || name == "cstring" || name == "int8" || name == "int16" ||
         name == "int32" || name == "int64" || name == "uint8" || name == "uint16" ||
         name == "uint32" || name == "uint64" || name == "uint" || name == "size_t";
}

/**
 * Pointer-like types: an opaque handle (`ptr` == C `void*`) or a NUL-terminated
 * byte string (`cstring` == C `const char*`). `nil` is their NULL.
 */
inline bool isPointerTypeName(const std::string& name) {
  return name == "ptr" || name == "cstring";
}

/**
 * Every integer spelling shares one numeric family at compile time: `int`
 * (64-bit signed) plus the FFI widths. The runtime holds an `int64`, so they
 * are mutually assignable; the annotation only records the width/signedness
 * the FFI layer will use when it marshals the value.
 */
inline bool isIntegerTypeName(const std::string& name) {
  return name == "int" || name == "int8" || name == "int16" || name == "int32" ||
         name == "int64" || name == "uint8" || name == "uint16" || name == "uint32" ||
         name == "uint64" || name == "uint" || name == "size_t";
}

/**
 * Human-readable form of a type for diagnostics: `int`, `string?`, `any`,
 * `int | string` for a union, `(int | string)?` for a nullable union, and
 * `fn(int, int): int` for a callback signature.
 */
inline std::string describeType(const TypeRef& type) {
  if (!type.isPresent()) return "any";
  if (type.isCallback()) {
    std::string out = "fn(";
    for (std::size_t i = 0; i < type.callbackParams().size(); ++i) {
      if (i != 0) out += ", ";
      out += type.callbackParams()[i];
    }
    out += "): ";
    out += type.callbackReturn().empty() ? "void" : type.callbackReturn();
    return out;
  }
  std::string base = type.name();
  if (type.isGeneric()) {
    base += "<";
    for (std::size_t i = 0; i < type.typeArgs.size(); ++i) {
      if (i != 0) base += ", ";
      base += describeType(type.typeArgs[i]);
    }
    base += ">";
  }
  if (type.isUnion()) {
    for (const std::string& alternative : type.alternatives()) {
      base += " | " + alternative;
    }
    // Parenthesize before the nullable `?` so `int | string | nil` is not read
    // as `int | string?`.
    return type.nullable ? "(" + base + ")?" : base;
  }
  return type.nullable ? base + "?" : base;
}

// ---------------------------------------------------------------- expressions

struct LiteralExpr {
  Value value;
};

/**
 * One piece of an interpolated string: either a literal chunk or an embedded
 * expression. The variant makes the two cases mutually exclusive by design,
 * so there is no "expr == nullptr means use text" convention to remember.
 */
struct InterpPart {
  std::variant<std::string, ExprPtr> content;
  int line = 1;
  int col = 1;

  bool isText() const { return std::holds_alternative<std::string>(content); }
  const std::string& text() const { return std::get<std::string>(content); }
  const ExprPtr& expr() const { return std::get<ExprPtr>(content); }
};

// "Hello ${name}!"
struct InterpExpr {
  std::vector<InterpPart> parts;
};

struct VariableExpr {
  std::string name;
};

struct ArrayExpr {
  std::vector<ExprPtr> elements;
};

/**
 * One `key: value` of a map literal.
 *
 * A scalar key (an identifier, a string literal or a numeric/bool/nil literal)
 * is stored as the text the runtime Map indexes by; any other key shape is an
 * expression evaluated at run time and normalized to its canonical
 * `toString()` form for the same reason. The alternative says which, so a
 * computed key can no longer be read as text (or the other way round) -- the
 * bug the two nullable fields invited.
 */
struct MapEntry {
  std::variant<std::string, ExprPtr> key;
  ExprPtr value;

  static MapEntry literal(std::string key, ExprPtr value) {
    return MapEntry{std::move(key), std::move(value)};
  }
  static MapEntry computed(ExprPtr key, ExprPtr value) {
    return MapEntry{std::move(key), std::move(value)};
  }

  bool isComputed() const { return std::holds_alternative<ExprPtr>(key); }

  /// The key text; empty for a computed key.
  const std::string& literalKey() const {
    static const std::string kNone;
    const auto* text = std::get_if<std::string>(&key);
    return text ? *text : kNone;
  }

  /// The key expression; null for a literal key.
  const ExprPtr& keyExpr() const {
    static const ExprPtr kNone;
    const auto* expr = std::get_if<ExprPtr>(&key);
    return expr ? *expr : kNone;
  }
};

struct MapExpr {
  std::vector<MapEntry> entries;
};

/**
 * One field of a `struct` declaration: a name plus an optional type annotation
 * (`struct Point { x: int; y: int; }`).
 */
struct StructField {
  std::string name;
  TypeRef type;
  /**
   * `x: int = 5;` on a class field (PHASE 6.8.1): the default the instance map
   * starts with instead of `nil`. Null for a struct field, which is always
   * supplied by the literal. Compile-time metadata only.
   */
  ExprPtr initializer;
  /**
   * Position of the field's name, so a diagnostic about the field points at it
   * (PHASE 6.8.1).
   */
  int line = 1;
  int col = 1;
  DocComment doc{};
};

/**
 * One named value in an annotation use: `@Route(path = "/users")`.
 */
struct AnnotationArgument {
  std::string name;
  ExprPtr value;
  int line = 1;
  int col = 1;
};

/**
 * `@Name` or `@Name(field = value, ...)` before a declaration. Annotations are
 * compile-time metadata: they emit no bytecode and the parser validates them
 * against the `@interface` declaration in the same module.
 */
struct AnnotationUse {
  /**
   * The spelling written in the source: `Route` for a local or an unqualified
   * imported annotation, `routes.Route` for a qualified one.
   */
  std::string name;
  /**
   * The module that declares the annotation, empty when this module does. It is
   * what `--annotations-json` publishes so a processor can find the fields of
   * an imported annotation.
   */
  std::string module;
  std::vector<AnnotationArgument> arguments;
  int line = 1;
  int col = 1;
};

/**
 * One entry of a struct literal (`Point { x: 1, y: 2 }`). The field name is
 * always an identifier, so no computed key is possible.
 */
struct StructLitEntry {
  std::string name;
  ExprPtr value;
};

/**
 * `Point { x: 1, y: 2 }` (PHASE 6.5). A struct value is a map at runtime, so
 * the literal compiles to the same NEWTABLE/SETTABLE sequence as a map
 * literal; `typeName` is kept so the compiler can check the field names and
 * types against the declaration.
 */
struct StructLitExpr {
  std::string typeName;
  std::vector<StructLitEntry> entries;
  /**
   * Explicit instantiation (`Box<int> { ... }`, post-1.0 generics). Empty means the
   * compiler infers the arguments from the field values.
   */
  std::vector<TypeRef> typeArgs = {};
};

struct UnaryExpr {
  Tok op = Tok::Nil;
  ExprPtr operand;
  int opLine = 1;
  int opCol = 1;
};

struct BinaryExpr {
  ExprPtr lhs;
  Tok op = Tok::Nil;
  ExprPtr rhs;
  int opLine = 1;
  int opCol = 1;
};

struct AssignExpr {
  /**
   * Invariant (enforced by the parser via isAssignable()): `target` is always
   * a VariableExpr, IndexExpr or MemberExpr. Any other shape is rejected at
   * parse time, so evaluators never need to re-check it at runtime.
   */
  ExprPtr target;
  Tok op = Tok::Eq;
  /**
   * Null for `++`/`--`, which have an implicit operand of one.
   */
  ExprPtr value;
  /**
   * Position of the assignment operator itself, which usually differs from
   * Expr::line/col of the enclosing node; kept intentionally for precise
   * diagnostics (same convention as BinaryExpr::opLine/opCol).
   */
  int opLine = 1;
  int opCol = 1;
  /**
   * `x++`/`x--` yield the value before the update; `++x`/`--x` yield the value
   * after it. Only meaningful when `op` is PlusPlus or MinusMinus.
   */
  bool postfix = false;
};

struct TernaryExpr {
  ExprPtr condition;
  ExprPtr thenExpr;
  ExprPtr elseExpr;
};

struct CallExpr {
  ExprPtr callee;
  std::vector<ExprPtr> args;
  /**
   * Explicit type arguments (`identity<int>(x)`, post-1.0 generics). Empty means the
   * compiler infers them from the arguments.
   */
  std::vector<TypeRef> typeArgs = {};
};

struct IndexExpr {
  ExprPtr object;
  ExprPtr index;
};

/**
 * `obj[start:end]` (slicing syntax): a half-open copy `[start, end)`. Either
 * bound may be omitted (`obj[:]`, `obj[1:]`, `obj[:3]`), which is represented
 * as a null `start`/`end`; a negative bound counts from the end and is clamped
 * to the valid range, exactly like the `slice`/`substr` methods. An optional
 * `step` (`obj[start:end:step]`) selects every `step`-th element and may be
 * negative to walk backwards. It is read-only (not an assignment target) and
 * compiles to one `$slice` helper call, so it adds no opcode.
 */
struct SliceExpr {
  ExprPtr object;
  ExprPtr start;
  ExprPtr end;
  ExprPtr step;
};

struct MemberExpr {
  ExprPtr object;
  std::string name;
  /**
   * `a?.b` (safe navigation, PHASE 6.5): when `object` is nil the whole
   * expression yields nil instead of raising "has no member". Plain `a.b`
   * leaves this false.
   */
  bool safe = false;
};

/**
 * `a!!` (PHASE 6.5): asserts the operand is not nil and yields it unchanged.
 * A nil operand raises a runtime error at the position of the operator.
 */
struct NonNullExpr {
  ExprPtr operand;
};

/**
 * `x as T` (item 43d): a checked downcast. The value keeps its runtime type;
 * the compiler tests `type(x) == "T"` and raises `cannot cast 'X' to 'T'`
 * otherwise, so the one way out of `any` is a check that can fail loudly
 * instead of a silent reinterpretation. `T` is exactly the vocabulary a `match`
 * type pattern tests (`isPatternTypeName`) plus a class name, and the test is
 * the same `type(v) == "T"` comparison, so the two cannot drift apart. Like
 * every type, it is erased: the bytecode carries the check, never the type.
 */
struct AsExpr {
  ExprPtr operand;
  TypeRef type;
};

/**
 * `await expr` (PHASE 11.1): unwrap the value a `Future` carries. It is only
 * valid inside an `async fn`; the parser enforces that, so the compiler never
 * sees a top-level or lambda `await`. A future is an ordinary map at run time
 * (see `Compiler::compileMakeFuture`), so the expression lowers to a few
 * existing opcodes and adds no opcode of its own.
 */
struct AwaitExpr {
  ExprPtr operand;
};

/**
 * `spawn expr` (PHASE 11.2.2): start an async call as a task and return its
 * pending future. It binds like `await`, so `spawn f()` is the common form.
 * Only valid inside an `async fn`; the parser enforces that. It lowers to a
 * call to the compiler-emitted scheduler helper, so it adds no opcode.
 */
struct SpawnExpr {
  ExprPtr operand;
};

/**
 * `yield()` (PHASE 11.2.2): hand the ready queue to other tasks. Only valid
 * inside an `async fn`; it lowers to a scheduler helper call.
 */
struct YieldExpr {};

struct RangeExpr {
  /**
   * A range is a lazy Value (Range{start, end, inclusive}); it never
   * materializes its elements. Iteration cost depends on the consumer:
   * `for (i in 0..10)` steps through the bounds without allocating an array
   * (see ForInStmt in the interpreter); builtins that must realize a sequence
   * (map/filter/reduce/...) expand it eagerly and are documented as such.
   */
  ExprPtr start;
  ExprPtr end;
  bool inclusive = false;
};

/**
 * `try expr` (PHASE 6.7.3): when the operand evaluates to an error value, the
 * enclosing function returns it immediately; otherwise the operand is yielded
 * unchanged. It is the propagation half of the error model (Rust's `?`), the
 * postfix `catch` is the recovery half. Both compile to `CALL $isError` plus a
 * conditional jump and a `RETURN`/`MOVE`, so neither adds an opcode.
 */
struct TryExpr {
  ExprPtr operand;
};

/**
 * `expr catch default` (PHASE 6.7.3): when the left side is an error value the
 * whole expression evaluates to `fallback`; otherwise it is the left value.
 * Left-associative and lower precedence than `??`, so `a() catch b() catch c`
 * recovers at the first failure.
 */
struct CatchExpr {
  ExprPtr operand;
  ExprPtr fallback;
};

struct LambdaExpr {
  /**
   * Always anonymous: `x => x * 2`, `(a, b) => a + b`, `() => { ... }`. An
   * implicit "no return" yields nil. Named functions are declared with
   * FnDeclStmt (`fn name() {}`).
   */
  std::vector<Param> params;
  /**
   * Always a block: an expression body (`x => x * 2`) is desugared by the
   * parser into a block holding a single `return`, so a compiler never has to
   * ask which shape it got. Named functions are declared with FnDeclStmt
   * (`fn name() {}`).
   */
  std::shared_ptr<BlockStmt> body;
  /**
   * Optional debug name, used only for diagnostics (a proto's name). The
   * parser sets it when it desugars a `class` method into a lambda, so a stack
   * trace or an arity error names the method instead of `<anonymous>`. Empty
   * for a lambda the user wrote, which keeps the existing `<anonymous>` name.
   */
  std::string name;
  /**
   * Optional return annotation, empty for a lambda the user wrote (the lambda
   * grammar has no `: ret` position). A `class` method carries its declared
   * return type here, so the body's `return` is checked like a named `fn`.
   */
  TypeRef returnType;
  /**
   * The class a `class` method belongs to, empty for a lambda the user wrote.
   * The compiler uses it to type the `self` a method captures, so an assignment
   * to `self.field` is checked against the field's annotation. Compile-time
   * metadata only; never reaches the bytecode.
   */
  std::string ownerClass;
  /**
   * `async fn` method of a class (PHASE 11.1): the lambda returns a `Future`
   * and its body may `await`. A user-written lambda cannot be async, so this is
   * only set by the class desugaring.
   */
  bool isAsync = false;
};

/**
 * One `case` of a `match`: one or more patterns (an or-pattern, like a
 * `switch` label list), an optional guard and the body to run. A `match`
 * statement gives each arm a `{ ... }` block (`body`); a `match` used as a
 * value gives it an expression (`value`), and exactly one of the two is set.
 */
struct MatchArm {
  std::vector<PatternPtr> patterns;
  ExprPtr guard;  // may be null
  StmtPtr body;   // BlockStmt, statement form
  ExprPtr value;  // expression form
};

/**
 * The same construct where a value is expected (`return match (...) { ... }`,
 * `let x = match (...) { ... }`, an argument). Each arm answers an expression
 * instead of running a block, and the first arm whose pattern matches (and
 * whose guard is true) produces the value of the whole `match`. It is an
 * expression, so the exhaustiveness rule still applies: the compiler has to
 * prove that some arm always answers.
 */
struct MatchExpr {
  ExprPtr subject;
  std::vector<MatchArm> arms;
  ExprPtr defaultValue;  // may be null
};

using ExprNode =
    std::variant<LiteralExpr, InterpExpr, VariableExpr, ArrayExpr, MapExpr, StructLitExpr,
                 UnaryExpr, BinaryExpr, AssignExpr, TernaryExpr, CallExpr, IndexExpr, SliceExpr,
                 MemberExpr, NonNullExpr, AsExpr, AwaitExpr, SpawnExpr, YieldExpr, RangeExpr,
                 TryExpr, CatchExpr, LambdaExpr, MatchExpr>;

struct Expr {
  /**
   * Position convention: every Expr/Stmt carries the line/col of the token
   * that starts (or, for operator nodes, produces) the node. Leaf nodes such
   * as LiteralExpr or BreakStmt deliberately have no extra position fields;
   * operator positions live as opLine/opCol on UnaryExpr, BinaryExpr and
   * AssignExpr only, so a diagnostic about an operator never depends on the
   * wrapper's position happening to match it.
   */
  ExprNode node;
  int line = 1;
  int col = 1;

  /**
   * Frees the tree iteratively instead of recursively, so a deep tree (a long
   * chain of binary operators, or nesting just under the parser's limit) does
   * not overflow the stack while being destroyed. See `teardownAst` below.
   */
  ~Expr();
};

// ----------------------------------------------------------------- statements

struct ExprStmt {
  ExprPtr expr;
};

struct LetStmt {
  /**
   * Declaration keyword semantics, modeled as a single enum so no invalid
   * state (e.g. "mutable and constant at once") can be represented:
   * Var   -> mutable binding; the initializer is optional (binds nil).
   * Let   -> immutable binding evaluated at runtime; requires an initializer.
   * Const -> immutable binding whose value is known at compile time;
   * requires an initializer with a constant expression
   * (literals, or references to previously declared consts).
   * The parser enforces every rule above, so the interpreter/compiler only
   * need to honor `kind != Tok::Var` for immutability.
   */
  std::string name;
  TypeRef type;               // optional annotation, e.g. `let x: int = 5`
  ExprPtr init;               // may be null only when kind == Tok::Var
  Tok kind = Tok::Var;        // Var | Let | Const
  /**
   * Frame slot reserved by `Compiler::hoistBlockFunctions` when this
   * declaration is a direct child of a block with hoisted functions. -1 when
   * no slot was reserved. Compiler bookkeeping only; the parser leaves it -1.
   */
  mutable int predeclaredSlot = -1;
  DocComment doc{};
  /**
   * `@Public let _name = ...`: a `_`-prefixed top-level binding is exported by
   * its own module (see `compileModuleBody`). Compile-time metadata only.
   */
  bool isPublic = false;
};

/**
 * A `class` method's declared signature (PHASE 6.8.1). A method is stored in
 * the instance map as a field holding a closure, so the compiler keeps the
 * signature to reject an assignment that would replace it with a value of the
 * wrong shape (`p.get = 5`) — otherwise the method disappears in silence and
 * the failure surfaces only at the next call. Compile-time metadata only.
 */
struct ClassMethodSig {
  std::string name;
  std::vector<Param> params;
  TypeRef returnType;
  /**
   * `async fn` method (PHASE 11.1): a replacement must be async too, or
   * `await obj.m()` would await a payload instead of a future.
   */
  bool isAsync = false;
};

/**
 * One method of a `class` declaration, kept with its body so inheritance can
 * copy an inherited method into a child's method table. A method is still
 * erased to a lambda in the generated constructor; this is parser metadata.
 */
struct ClassMethodInfo {
  std::string name;
  std::vector<Param> params;
  TypeRef returnType;
  StmtPtr body;
  /**
   * The class that declared the method. An inherited method keeps its
   * declarer, so `self` is typed against the fields that class declared.
   */
  std::string ownerClass;
  bool isAsync = false;
  /**
   * `@Override`: the method asserts it overrides a method the parent declares
   * (or a method an implemented interface requires). The parser validates the
   * assertion and the flag emits nothing.
   */
  bool isOverride = false;
  /**
   * True when an `init` body mentions `super(...)` or `super.init`; the
   * generated constructor then leaves the parent init call to the user.
   */
  bool callsSuperInit = false;
  int line = 1;
  int col = 1;
  DocComment doc{};
};

/**
 * A `class` declaration before the parser expands it into constructor and
 * helper functions. Keeping the fields, methods and parent together lets a
 * child class be expanded after the whole module is parsed, so a parent may be
 * declared later in the file (classes are hoisted, like `fn`).
 */
struct ClassInfo {
  std::string name;
  /**
   * Visible spelling of the parent class, empty when there is none.
   */
  std::string parent;
  /**
   * Fields and methods declared by this class, not inherited ones.
   */
  std::vector<StructField> fields;
  std::vector<ClassMethodInfo> methods;
  std::vector<std::string> interfaces;
  /**
   * Base-class chain, nearest first, used for assignability.
   */
  std::vector<std::string> ancestors;
  /**
   * True when the shape already contains inherited fields and methods. The
   * module scanner returns resolved shapes, so the importing parser does not
   * try to resolve the parent again in a module it cannot see.
   */
  bool resolved = false;
  int line = 1;
  int col = 1;
  DocComment doc{};
};

/**
 * One operand of an `asm fn` instruction (PHASE 13). The parser keeps the
 * surface syntax target-neutral: a register or label is a name, an immediate is
 * an integer and a memory operand is a base register, an optional scaled index
 * and a displacement. The x86-64 assembler resolves the names and rejects a
 * form it does not support; the VM and the WebAssembly backend never look at
 * the body.
 */
struct AsmOperand {
  enum class Kind { Register, Immediate, Memory, Label };
  enum class Width { None, Byte, Word, Dword, Qword };

  Kind kind = Kind::Register;
  std::string name;       // Register: the register spelling; Label: the target
  std::int64_t imm = 0;   // Immediate: the value
  std::string base;       // Memory: the base register
  std::string index;      // Memory: the optional index register
  int scale = 1;          // Memory: index scale, 1/2/4/8
  std::int64_t disp = 0;  // Memory: the displacement
  Width width = Width::None;  // Memory: optional explicit operand width
};

/**
 * One instruction of an `asm fn` body: a mnemonic plus its operands, each with
 * the source position of the instruction for diagnostics. A `@name:` definition
 * (PHASE 16.1) carries the name in `label` and an empty `mnemonic`; the
 * assembler binds every label before it emits the body, so a forward jump
 * resolves.
 */
struct AsmInstruction {
  std::string mnemonic;
  std::vector<AsmOperand> operands;
  std::string label;
  int line = 1;
  int col = 1;
};

/**
 * The `@Deprecated` state of a declaration or of a binding: absent, a plain
 * deprecation, or one marked `forRemoval = true` (Java's flag). A use of a
 * `forRemoval` function warns with a stronger wording. Compile-time metadata
 * only; it never reaches the bytecode.
 */
struct Deprecation {
  bool present = false;
  bool forRemoval = false;
};

struct FnDeclStmt {
  /**
   * `body` follows the same convention as LambdaExpr::body: always a
   * BlockStmt. A function whose body has no ReturnStmt (or a bare `return;`)
   * implicitly evaluates to nil; the interpreter handles that, so an explicit
   * returnsValue flag would be redundant here.
   */
  std::string name;
  std::vector<Param> params;
  TypeRef returnType;  // optional, e.g. `fn f(): int`
  StmtPtr body;  // BlockStmt; null for a `native fn` (no body)
  /**
   * `native fn name(params): ret;` (PHASE 6.5): a bodyless declaration that
   * binds `name` to a native function the host registered (see
   * `registerBuiltins`). The parser rejects a body on a native declaration, so
   * `body` is null exactly when this is true.
   */
  bool isNative = false;
  /**
   * `@MustUse fn f() ...` (PHASE 6.7.5): the caller must do something with the
   * return value. Discarding a call to it is a compile-time warning, not an
   * error, so inference never rejects a program that would have run. `_ = f();`
   * acknowledges the discard.
   */
  bool mustUse = false;
  /**
   * `@Deprecated fn f() ...`: every read of the name is a compile-time warning,
   * not an error. The warning is emitted at the use site, so a call, a callback
   * reference and an assignment of the function all report it once. A
   * `forRemoval = true` argument strengthens the wording. Compile-time metadata
   * only; never reaches the bytecode.
   */
  Deprecation deprecation;
  /**
   * `@Test fn name() ...`: a test entry point for `oskelp test`. The function
   * is ordinary code; the flag only lets the compiler list it for the test
   * harness. Compile-time metadata, never emitted.
   */
  bool isTest = false;
  /**
   * `extern "C" { fn printf(fmt: cstring, ...): int; }` (PHASE 6.6): a C
   * variadic declaration. `params` holds the named parameters; the trailing
   * `...` is this flag, so a variadic declaration is told apart from a fixed
   * one with the same named prefix (`printf(a: int)` is not `printf(a: int,
   * ...)`). Only a declaration inside an `extern "C"` block may set it.
   */
  bool cVariadic = false;
  /**
   * True when this declaration is the constructor a `class` desugared into. A
   * class is erased to a plain `fn`, so this is the only way the compiler can
   * tell which globals are class names; it records them so the REPL can accept
   * a class name as a type annotation in a later entry (see
   * `Compiler::classNames`). Compile-time metadata only; never reaches the
   * bytecode.
   */
  bool isClassConstructor = false;
  /**
   * The declared fields of the class this declaration constructs, empty for an
   * ordinary `fn`. The compiler records them so an assignment to `self.field`
   * (or to a field of a typed instance) is checked against the field's
   * annotation, exactly like a struct literal's values. Compile-time metadata
   * only; never reaches the bytecode.
   */
  std::vector<StructField> classFields{};
  /**
   * The declared signature of every method of the class this declaration
   * constructs, empty for an ordinary `fn`. A method is a field holding a
   * closure, so without this an assignment could replace it with any value and
   * the method would vanish without a diagnostic (PHASE 6.8.1).
   */
  std::vector<ClassMethodSig> classMethods{};
  /**
   * Parent class spelling and the effective ancestors/interfaces of the class.
   * They are compile-time metadata used to make a child assignable to its base
   * class and to the interfaces the base implements.
   */
  std::string classParent{};
  std::vector<std::string> classAncestors{};
  std::vector<std::string> classInterfaces{};
  /**
   * The class declaration this constructor came from, with its own fields and
   * methods. The REPL seeds a later entry's parser from it, so a child class
   * may extend a class declared in an earlier entry. Null for an ordinary `fn`.
   */
  std::shared_ptr<ClassInfo> classInfo{};
  /**
   * `async fn f(): T` (PHASE 11.1): the declaration returns a `Future` whose
   * payload is `T`, and its body may `await`. The annotation stays `T`; the
   * compiler stores `Future` in the call-site type table and wraps each
   * returned value in a future map.
   */
  bool isAsync = false;
  /**
   * `@Route(...) fn f() ...`: user annotations attached to the declaration.
   * Compile-time metadata only; they never reach the bytecode.
   */
  std::vector<AnnotationUse> annotations{};
  /**
   * `asm fn name(params): ret { ... }` (PHASE 13): a function whose body is
   * x86-64 assembly instead of Oskel. The declaration is a native binding at
   * run time (the compiler emits the same `GETGLOBAL`/`SETGLOBAL` shape as a
   * `native fn`), so `isNative` is set too; `body` stays null. The VM cannot
   * execute it and seeds a trap; the AOT backend emits it; WebAssembly rejects
   * a used one. The body is module-level metadata, like `extern "C"`.
   */
  bool isAsm = false;
  std::vector<AsmInstruction> asmBody{};
  /**
   * Type parameters of a generic function (`fn identity<T>(x: T): T`,
   * post-1.0 generics). Empty for an ordinary function. Compile-time metadata only: the
   * function is compiled once and every call substitutes the arguments.
   */
  std::vector<std::string> typeParams{};
  /**
   * `export fn name(params): ret { ... }` (PHASE 10.5): the function is also an
   * entry point of a library build, callable from C. It stays an ordinary
   * function for Oskel code -- the modifier adds an external symbol, not a new
   * kind of callable -- so nothing else about the declaration changes. The
   * signature is restricted to the C-representable types; the compiler rejects
   * the rest rather than export a shape the ABI cannot describe.
   */
  bool isExport = false;
  /**
   * `@Public fn _name() ...`: a `_`-prefixed top-level name is exported by its
   * own module. Without it a leading `_` is private and left out of the module
   * table; this flag is the only way to export such a name. Compile-time
   * metadata only; the name is already in the table's local scope.
   */
  bool isPublic = false;
  /**
   * Frame slot reserved by `Compiler::hoistBlockFunctions` when this
   * declaration is a direct child of a block with hoisted functions. -1 when
   * no slot was reserved. Compiler bookkeeping only; the parser leaves it -1.
   */
  mutable int predeclaredSlot = -1;
  DocComment doc{};
};

/**
 * `struct Point { x: int; y: int; }` (PHASE 6.5). A data-only type: no
 * methods, no inheritance. It is compile-time metadata that tells the compiler
 * the field names and their optional types; a `Point { ... }` literal then
 * builds a plain map (see StructLitExpr), so the declaration itself emits no
 * bytecode and adds no opcode.
 */
struct StructDeclStmt {
  std::string name;
  std::vector<StructField> fields;
  /**
   * `@Route(...) struct S { ... }`: compile-time metadata only.
   */
  std::vector<AnnotationUse> annotations{};
  /**
   * Type parameters of a generic struct (`struct Box<T> { value: T; }`,
   * post-1.0 generics). Compile-time metadata only: a value is still a plain map.
   */
  std::vector<std::string> typeParams{};
  DocComment doc{};
};

/**
 * One member of an `enum` declaration. `value` is the folded integer value:
 * members without an explicit `= expr` continue from the previous value, as in
 * C. The declaration is compile-time metadata (it emits no bytecode), so a
 * member is resolved to a `LOADK` of this value at every use.
 */
struct EnumMember {
  std::string name;
  int64_t value = 0;
  int line = 1;
  int col = 1;
  DocComment doc{};
};

/**
 * `enum Color { RED, GREEN = 5, BLUE }` (PHASE 6.9). A scoped set of integer
 * constants. `Color.RED` and a bare `RED` (when exactly one enum declares it)
 * both compile to the integer; no runtime value or global is created.
 */
struct EnumDeclStmt {
  std::string name;
  std::vector<EnumMember> members;
  /**
   * `@Route(...) enum E { ... }`: compile-time metadata only.
   */
  std::vector<AnnotationUse> annotations{};
  DocComment doc{};
};

/**
 * `@interface Name { field: type = default; ... }`. An annotation declaration
 * is compile-time metadata: it emits no bytecode, and the parser keeps it in
 * its annotation table to validate every `@Name` use in the module. `fields`
 * reuses `StructField` (name, type and optional default).
 */
struct AnnotationDeclStmt {
  std::string name;
  std::vector<StructField> fields;
  DocComment doc{};
};

struct BlockStmt {
  std::vector<StmtPtr> stmts;
};

struct IfStmt {
  ExprPtr condition;
  StmtPtr thenBranch;
  StmtPtr elseBranch;  // may be null
};

struct WhileStmt {
  ExprPtr condition;
  StmtPtr body;
  /**
   * `outer: while ...` names the loop, so `break outer;`/`continue outer;`
   * inside a nested loop can target it. Empty for an unlabeled loop.
   */
  std::string label;
};

/**
 * `do { ... } while (cond);` (PHASE 6.5): a post-test loop. The body runs once
 * before the condition is evaluated, so the body always runs at least once.
 * It is a distinct node from WhileStmt so `continue` jumps to the condition
 * (not the top) and the body's scope is entered before the first test.
 */
struct DoWhileStmt {
  StmtPtr body;
  ExprPtr condition;
  std::string label;
};

struct ForStmt {
  /**
   * Classic C-style loop, a distinct node from ForInStmt on purpose: the
   * three optional parts are nullable by design -- `init` may be null (or any
   * statement, typically LetStmt), and a null `condition`/`step` means
   * "always true" / "no step" (e.g. `for (;;)`, while-style loops).
   */
  StmtPtr init;  // may be null
  ExprPtr condition;  // may be null: loop runs until break/return
  ExprPtr step;       // may be null
  StmtPtr body;
  std::string label;
};

struct ForInStmt {
  /**
   * Iterates arrays, strings (by UTF-8 char), maps (by key) and ranges.
   * Ranges are consumed lazily from their bounds instead of being expanded
   * into a temporary vector, so `for i in 0..1_000_000 {}` stays O(1) memory.
   * `valueVar` is empty for the single-variable form; when it is set
   * (`for k, v in map`) the first variable receives the key and the second the
   * matching value, so a map is walked as key/value pairs.
   */
  std::string var;
  std::string valueVar;
  ExprPtr iterable;
  StmtPtr body;
  std::string label;
};

struct BreakStmt {
  /**
   * Empty targets the innermost loop; a name targets the innermost enclosing
   * loop declared with that label.
   */
  std::string label;
};

struct ContinueStmt {
  std::string label;
};

struct ReturnStmt {
  ExprPtr value;  // may be null
};

/**
 * `defer { ... }`: registers a block to run when the enclosing scope exits,
 * whether it exits normally (falling off the end), through `return`, or
 * through `break`/`continue` that leave the scope. Deferred blocks run in
 * LIFO order (the last one declared runs first), like Go's `defer`.
 *
 * The body is always a BlockStmt, so it creates its own scope and its own
 * nested defers. A `defer` may only appear inside a function body: at the
 * program top level there is no scope exit to attach it to.
 */
struct DeferStmt {
  StmtPtr body;  // BlockStmt
};

/**
 * `import std.math;` / `import std.math.*;` / `import std.math as m;` /
 * `import { sqrt, pow } from std.math;`.
 *
 * The declaration always names a module with its dotted path (`std.math`).
 * `mode` selects how its public names enter the current scope:
 * Qualified -> bound under the path (`std.math.sqrt`) or under `alias`;
 * Wildcard  -> every public name enters the scope unqualified (`sqrt`);
 * Selective -> only `names` enter the scope unqualified (`sqrt`, `pow`).
 */
struct ImportStmt {
  enum class Mode { Qualified, Wildcard, Selective };

  std::string module;        // dotted path, e.g. "std.math"
  Mode mode = Mode::Qualified;
  std::string alias;         // Qualified only: bound under this name instead
  std::vector<std::string> names;  // Selective only: the selected names
  DocComment doc{};
};

/**
 * One `case` of a `switch`. `values` holds the case labels, each a literal
 * (`case 1:`) or a range (`case 10..=20:`). A case with several labels
 * (`case 2: case 3:`) matches if any of them does. There is no fallthrough:
 * the body of the matching case is the only one that runs.
 */
struct SwitchCase {
  std::vector<ExprPtr> values;
  StmtPtr body;  // BlockStmt
};

/**
 * `switch (subject) { case 1: { ... } case 2: case 3: { ... } default: { ... } }`.
 * The subject is evaluated exactly once and compared against each case label
 * (equality for literals, membership for ranges). A null `defaultBody` means
 * there is no `default` clause; an empty block is a distinct, present clause.
 */
struct SwitchStmt {
  ExprPtr subject;
  std::vector<SwitchCase> cases;
  StmtPtr defaultBody;  // may be null
};

// A `match` pattern (PHASE 6.10.1). A pattern is a compile-time description of
// one test plus the names it binds; it adds no opcode and no runtime type, so
// the VM, the AOT backend and WebAssembly agree by construction.

/**
 * `1`, `-2`, `"a"`, `true`, `nil`, `Color.RED`, `LIMIT`: a fixed value,
 * compared with `EQ`.
 */
struct LiteralPattern {
  ExprPtr value;
};

/**
 * `1..5`, `0..=10`: an integer range, tested with `IN`.
 */
struct RangePattern {
  ExprPtr begin;
  ExprPtr end;
  bool inclusive = false;
};

/**
 * `int`, `string`, `bool`, `double`, `float`, `error`, `array`, `map`,
 * `function`, `range` or a class name: a runtime type test (`type(v) == T`).
 * Refutable, and it narrows the subject inside the arm.
 */
struct TypePattern {
  std::string name;
};

/**
 * `error(e)`: tests `type(v) == "error"` and binds the error to `e`. The
 * binding is empty for the bare `error` pattern.
 */
struct ErrorPattern {
  std::string binding;
};

/**
 * `let name`: an irrefutable catch-all that binds the subject.
 */
struct BindingPattern {
  std::string name;
};

/**
 * `_`: an irrefutable catch-all that binds nothing.
 */
struct WildcardPattern {};

/**
 * `Point { x, y: int }`: destructure a map by field. A struct is erased to a
 * map, so a struct pattern can only check "is a map"; a class name is checked
 * exactly (`type(v) == "Point"`).
 */
struct StructPattern {
  std::string typeName;
  std::vector<std::pair<std::string, PatternPtr>> fields;
};

/**
 * `[a, b]`, `[first, ...rest]`: destructure an array. `rest` is null when the
 * pattern has no `...rest` part.
 */
struct ArrayPattern {
  std::vector<PatternPtr> elements;
  PatternPtr rest;
};

using PatternNode = std::variant<LiteralPattern, RangePattern, TypePattern, ErrorPattern,
                                 BindingPattern, WildcardPattern, StructPattern, ArrayPattern>;

struct Pattern {
  PatternNode node;
  int line = 0;
  int col = 0;
};

/**
 * `match (subject) { case PATTERN: { ... } default: { ... } }` (PHASE 6.10.1).
 * The subject is evaluated once, the arms are tested in order, and the first
 * pattern that matches (with a true guard) runs. The match must be exhaustive:
 * a `default`, a `let`/`_` pattern, every member of an enum subject, or every
 * alternative of a union subject. Patterns lower to existing opcodes.
 */
struct MatchStmt {
  ExprPtr subject;
  std::vector<MatchArm> arms;
  StmtPtr defaultBody;  // may be null
};

/**
 * `extern "C" { fn name(params): ret; ... }` or `extern fn name(params): ret;`
 * (PHASE 6.6). A declaration of C functions: the ABI string (`"C"` is the only
 * one supported) plus the functions it declares. The single-line form is sugar
 * for a one-entry block with an implicit `"C"` ABI, so both spellings share one
 * representation. Each declaration is a bodyless `FnDeclStmt` with `isNative`
 * set, so it follows exactly the `native fn` path: it emits no bytecode and only
 * records a signature for call checking. The declaration is module-level
 * metadata, like `import`, `struct` and `native fn`, and is erased before the
 * bytecode.
 *
 * This is the *declaration* half of the FFI. Binding the symbol to a real C
 * function (the marshalling and the call lowering without a host FFI library) is a later
 * slice; until then the name binds to the host function of the same name, just
 * like `native fn`.
 */
struct ExternBlockStmt {
  std::string abi;                 // the ABI string literal, e.g. "C"
  std::vector<FnDeclStmt> decls;   // each `fn ...;`, all `isNative`
  DocComment doc{};
};

using StmtNode = std::variant<ExprStmt, LetStmt, FnDeclStmt, StructDeclStmt, EnumDeclStmt,
                              AnnotationDeclStmt, BlockStmt, IfStmt, WhileStmt, DoWhileStmt,
                              ForStmt, ForInStmt, BreakStmt, ContinueStmt, ReturnStmt, ImportStmt,
                              SwitchStmt, MatchStmt, DeferStmt, ExternBlockStmt>;

struct Stmt {
  StmtNode node;
  int line = 1;
  int col = 1;

  /**
   * Iterative teardown, same rationale as `Expr::~Expr`.
   */
  ~Stmt();
};

/**
 * Moves the child nodes of `expr`/`stmt` into the work lists, so the caller can
 * free the whole subtree without recursing: the node itself stays alive until
 * its own `ExprPtr`/`StmtPtr` is dropped, but it no longer owns its children
 * once they are moved out. A null child is skipped.
 */
inline void pushChild(std::vector<ExprPtr>& exprs, ExprPtr& child) {
  if (child) exprs.push_back(std::move(child));
}
inline void pushChild(std::vector<StmtPtr>& stmts, StmtPtr& child) {
  if (child) stmts.push_back(std::move(child));
}

/**
 * A pattern owns its value expressions and, for a destructuring pattern, its
 * nested patterns. `collectNodeChildren` moves them out through here so the
 * teardown stays iterative like the rest of the tree.
 */
inline void collectPatternChildren(Pattern& pattern, std::vector<ExprPtr>& exprs) {
  std::visit(
      [&](auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, LiteralPattern>) {
          pushChild(exprs, node.value);
        } else if constexpr (std::is_same_v<T, RangePattern>) {
          pushChild(exprs, node.begin);
          pushChild(exprs, node.end);
        } else if constexpr (std::is_same_v<T, StructPattern>) {
          for (auto& field : node.fields) {
            if (field.second) collectPatternChildren(*field.second, exprs);
          }
        } else if constexpr (std::is_same_v<T, ArrayPattern>) {
          for (PatternPtr& element : node.elements) {
            if (element) collectPatternChildren(*element, exprs);
          }
          if (node.rest) collectPatternChildren(*node.rest, exprs);
        }
      },
      pattern.node);
}

/**
 * Every AST node names its children here, in one place. `collectChildren`
 * visits the variant, so a new alternative without a branch fails the
 * `static_assert` below instead of silently leaking its subtree.
 */
template <class>
inline constexpr bool astDependentFalse = false;

template <class Node>
inline void collectNodeChildren(Node& node, std::vector<ExprPtr>& exprs,
                                std::vector<StmtPtr>& stmts) {
  using T = std::decay_t<Node>;
  if constexpr (std::is_same_v<T, LiteralExpr> || std::is_same_v<T, VariableExpr> ||
                std::is_same_v<T, YieldExpr> || std::is_same_v<T, BreakStmt> ||
                std::is_same_v<T, ContinueStmt> || std::is_same_v<T, ImportStmt>) {
    // Leaves.
  } else if constexpr (std::is_same_v<T, InterpExpr>) {
    for (InterpPart& part : node.parts) {
      if (auto* inner = std::get_if<ExprPtr>(&part.content)) pushChild(exprs, *inner);
    }
  } else if constexpr (std::is_same_v<T, ArrayExpr>) {
    for (ExprPtr& element : node.elements) pushChild(exprs, element);
  } else if constexpr (std::is_same_v<T, MapExpr>) {
    for (MapEntry& entry : node.entries) {
      if (auto* key = std::get_if<ExprPtr>(&entry.key)) pushChild(exprs, *key);
      pushChild(exprs, entry.value);
    }
  } else if constexpr (std::is_same_v<T, StructLitExpr>) {
    for (StructLitEntry& entry : node.entries) pushChild(exprs, entry.value);
  } else if constexpr (std::is_same_v<T, UnaryExpr>) {
    pushChild(exprs, node.operand);
  } else if constexpr (std::is_same_v<T, BinaryExpr>) {
    pushChild(exprs, node.lhs);
    pushChild(exprs, node.rhs);
  } else if constexpr (std::is_same_v<T, AssignExpr>) {
    pushChild(exprs, node.target);
    pushChild(exprs, node.value);
  } else if constexpr (std::is_same_v<T, TernaryExpr>) {
    pushChild(exprs, node.condition);
    pushChild(exprs, node.thenExpr);
    pushChild(exprs, node.elseExpr);
  } else if constexpr (std::is_same_v<T, MatchExpr>) {
    pushChild(exprs, node.subject);
    for (MatchArm& arm : node.arms) {
      for (PatternPtr& pattern : arm.patterns) {
        if (pattern) collectPatternChildren(*pattern, exprs);
      }
      pushChild(exprs, arm.guard);
      pushChild(exprs, arm.value);
    }
    pushChild(exprs, node.defaultValue);
  } else if constexpr (std::is_same_v<T, CallExpr>) {
    pushChild(exprs, node.callee);
    for (ExprPtr& arg : node.args) pushChild(exprs, arg);
  } else if constexpr (std::is_same_v<T, IndexExpr>) {
    pushChild(exprs, node.object);
    pushChild(exprs, node.index);
  } else if constexpr (std::is_same_v<T, SliceExpr>) {
    pushChild(exprs, node.object);
    pushChild(exprs, node.start);
    pushChild(exprs, node.end);
    pushChild(exprs, node.step);
  } else if constexpr (std::is_same_v<T, MemberExpr>) {
    pushChild(exprs, node.object);
  } else if constexpr (std::is_same_v<T, NonNullExpr>) {
    pushChild(exprs, node.operand);
  } else if constexpr (std::is_same_v<T, AsExpr>) {
    pushChild(exprs, node.operand);
  } else if constexpr (std::is_same_v<T, AwaitExpr>) {
    pushChild(exprs, node.operand);
  } else if constexpr (std::is_same_v<T, SpawnExpr>) {
    pushChild(exprs, node.operand);
  } else if constexpr (std::is_same_v<T, RangeExpr>) {
    pushChild(exprs, node.start);
    pushChild(exprs, node.end);
  } else if constexpr (std::is_same_v<T, TryExpr>) {
    pushChild(exprs, node.operand);
  } else if constexpr (std::is_same_v<T, CatchExpr>) {
    pushChild(exprs, node.operand);
    pushChild(exprs, node.fallback);
  } else if constexpr (std::is_same_v<T, LambdaExpr>) {
    // The body is a block, not a statement in a list of its own, so its
    // statements move out here -- but only when this lambda owns the block
    // alone. The parser aliases one block into several owners (a class method's
    // body, an interface default injected into every implementing class), and
    // emptying a shared block here would gut the other owner's method. A shared
    // block is left untouched and is torn down normally when its last owner
    // goes.
    if (node.body && node.body.use_count() == 1) {
      for (StmtPtr& statement : node.body->stmts) pushChild(stmts, statement);
    }
  } else if constexpr (std::is_same_v<T, ExprStmt>) {
    pushChild(exprs, node.expr);
  } else if constexpr (std::is_same_v<T, LetStmt>) {
    pushChild(exprs, node.init);
  } else if constexpr (std::is_same_v<T, FnDeclStmt>) {
    pushChild(stmts, node.body);
    for (AnnotationUse& use : node.annotations) {
      for (AnnotationArgument& arg : use.arguments) pushChild(exprs, arg.value);
    }
  } else if constexpr (std::is_same_v<T, StructDeclStmt> || std::is_same_v<T, EnumDeclStmt>) {
    for (AnnotationUse& use : node.annotations) {
      for (AnnotationArgument& arg : use.arguments) pushChild(exprs, arg.value);
    }
  } else if constexpr (std::is_same_v<T, AnnotationDeclStmt>) {
    for (StructField& field : node.fields) pushChild(exprs, field.initializer);
  } else if constexpr (std::is_same_v<T, BlockStmt>) {
    for (StmtPtr& inner : node.stmts) pushChild(stmts, inner);
  } else if constexpr (std::is_same_v<T, IfStmt>) {
    pushChild(exprs, node.condition);
    pushChild(stmts, node.thenBranch);
    pushChild(stmts, node.elseBranch);
  } else if constexpr (std::is_same_v<T, WhileStmt>) {
    pushChild(exprs, node.condition);
    pushChild(stmts, node.body);
  } else if constexpr (std::is_same_v<T, DoWhileStmt>) {
    pushChild(stmts, node.body);
    pushChild(exprs, node.condition);
  } else if constexpr (std::is_same_v<T, ForStmt>) {
    pushChild(stmts, node.init);
    pushChild(exprs, node.condition);
    pushChild(exprs, node.step);
    pushChild(stmts, node.body);
  } else if constexpr (std::is_same_v<T, ForInStmt>) {
    pushChild(exprs, node.iterable);
    pushChild(stmts, node.body);
  } else if constexpr (std::is_same_v<T, ReturnStmt>) {
    pushChild(exprs, node.value);
  } else if constexpr (std::is_same_v<T, SwitchStmt>) {
    pushChild(exprs, node.subject);
    for (SwitchCase& entry : node.cases) {
      for (ExprPtr& value : entry.values) pushChild(exprs, value);
      pushChild(stmts, entry.body);
    }
    pushChild(stmts, node.defaultBody);
  } else if constexpr (std::is_same_v<T, MatchStmt>) {
    pushChild(exprs, node.subject);
    for (MatchArm& arm : node.arms) {
      for (PatternPtr& pattern : arm.patterns) {
        if (pattern) collectPatternChildren(*pattern, exprs);
      }
      pushChild(exprs, arm.guard);
      pushChild(stmts, arm.body);
    }
    pushChild(stmts, node.defaultBody);
  } else if constexpr (std::is_same_v<T, DeferStmt>) {
    pushChild(stmts, node.body);
  } else if constexpr (std::is_same_v<T, ExternBlockStmt>) {
    for (FnDeclStmt& decl : node.decls) pushChild(stmts, decl.body);
  } else {
    static_assert(astDependentFalse<T>, "collectNodeChildren: add the new AST node here");
  }
}

template <class Ast>
inline void collectChildren(Ast& ast, std::vector<ExprPtr>& exprs, std::vector<StmtPtr>& stmts) {
  std::visit([&](auto& node) { collectNodeChildren(node, exprs, stmts); }, ast.node);
}

inline void teardownAst(std::vector<ExprPtr> exprs, std::vector<StmtPtr> stmts) {
  while (!exprs.empty() || !stmts.empty()) {
    if (!exprs.empty()) {
      ExprPtr node = std::move(exprs.back());
      exprs.pop_back();
      // A tree node is the sole owner of its children; a shared node (which a
      // tree never has) is left to its other owners. Moving the children out
      // before the node's last reference drops keeps the destructor from
      // recursing: when it runs, it finds nothing left to free.
      if (node && node.use_count() == 1) collectChildren(*node, exprs, stmts);
    } else {
      StmtPtr node = std::move(stmts.back());
      stmts.pop_back();
      if (node && node.use_count() == 1) collectChildren(*node, exprs, stmts);
    }
  }
}

inline Expr::~Expr() {
  std::vector<ExprPtr> exprs;
  std::vector<StmtPtr> stmts;
  collectChildren(*this, exprs, stmts);
  teardownAst(std::move(exprs), std::move(stmts));
}

inline Stmt::~Stmt() {
  std::vector<ExprPtr> exprs;
  std::vector<StmtPtr> stmts;
  collectChildren(*this, exprs, stmts);
  teardownAst(std::move(exprs), std::move(stmts));
}

template <class T>
ExprPtr makeExpr(T node, int line, int col) {
  auto expr = std::make_shared<Expr>();
  expr->node = std::move(node);
  expr->line = line;
  expr->col = col;
  return expr;
}

template <class T>
StmtPtr makeStmt(T node, int line, int col) {
  auto stmt = std::make_shared<Stmt>();
  stmt->node = std::move(node);
  stmt->line = line;
  stmt->col = col;
  return stmt;
}

/**
 * The block a statement wraps, or null when the statement is not one. The
 * aliasing constructor shares ownership with `stmt`, so the block lives exactly
 * as long as the statement that holds it -- a class method's body can be handed
 * to the lambda the parser synthesizes for it without a copy.
 */
inline std::shared_ptr<BlockStmt> asBlock(const StmtPtr& stmt) {
  if (!stmt) return nullptr;
  const auto* block = std::get_if<BlockStmt>(&stmt->node);
  if (block == nullptr) return nullptr;
  return std::shared_ptr<BlockStmt>(stmt, const_cast<BlockStmt*>(block));
}
