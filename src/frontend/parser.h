#pragma once

#include <algorithm>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "frontend/ast.h"
#include "frontend/lexer.h"

// The attributes parsed before a declaration. `@MustUse`, `@Test`,
// `@Deprecated` and `@Public` have compiler semantics; the rest are user
// annotations validated against `@interface`.
struct AttributeSet {
  bool mustUse = false;
  bool test = false;
  Deprecation deprecation;
  // `@Public`: a top-level `_`-prefixed name is exported by its own module.
  bool isPublic = false;
  std::vector<AnnotationUse> annotations;
};

class Parser {
 public:
  explicit Parser(std::vector<Token> tokens, std::string where = "<source>");

  // Parses a whole program: a sequence of statements until end of input.
  StmtPtr parseProgram();

  // The doc comment at the very top of the file documents the module; it is
  // consumed by `parseProgram`, so it never also documents the first
  // declaration. Empty when the file has no leading doc comment.
  const DocComment& moduleDoc() const { return moduleDoc_; }

  // Fold `const` declarations after the program has been parsed: evaluate
  // each const initializer at compile time and replace uses of the constant
  // in the top-level statements with literal nodes (see foldConstant).
  void resolveTopLevelConsts(StmtPtr& program);

  // RAII helper: sets the parser's "program statement level" flag, so top-level
  // `const` initializers skip eager folding (they are folded by
  // resolveTopLevelConsts after the whole program is parsed). Nested blocks
  // clear the flag again, keeping their eager per-statement folding.
  class TopLevelScope {
   public:
    explicit TopLevelScope(bool& flag, bool value = true);
    ~TopLevelScope();
    TopLevelScope(const TopLevelScope&) = delete;
    TopLevelScope& operator=(const TopLevelScope&) = delete;

   private:
    bool& flag_;
    bool previous_;
  };

  // Parses one complete expression and requires the end of input. The
  // terminator is the caller's decision, never a tolerance of the expression:
  // string interpolation holds an expression (`"${a + 1}"`) and rejects a `;`,
  // while the REPL accepts one (`x + 1;`) because a typed terminator must not
  // turn the entry into a statement that prints nothing.
  ExprPtr parseFullExpression(bool allowTerminator = false);

  // Makes the `struct` names declared by earlier REPL entries visible to this
  // parser, so a literal (`Point { ... }`) or an annotation written in a later
  // entry is still recognized. A file parse never needs this: every struct is
  // declared in the same source. Only `structNames_` is seeded, so re-declaring
  // a struct in a later entry stays allowed, exactly like redefining a `let`
  // or a `fn`.
  void seedStructNames(const std::unordered_set<std::string>& names) {
    structNames_.insert(names.begin(), names.end());
  }

  // Generic struct arities from earlier REPL entries, so `Box<int>` is accepted
  // (and a wrong argument count rejected) after the declaration's entry ended.
  void seedGenericStructArities(const std::unordered_map<std::string, std::size_t>& arities) {
    genericStructArities_.insert(arities.begin(), arities.end());
  }

  // Makes the `class` names declared by earlier REPL entries visible to this
  // parser, so a class name used as a type annotation in a later entry is still
  // recognized (a class desugars to a top-level `fn`, so the parser has no
  // other way to know the name denotes a type). A file parse never needs this.
  void seedClassNames(const std::unordered_set<std::string>& names) {
    classNames_.insert(names.begin(), names.end());
  }

  // Makes the `enum` names declared by earlier REPL entries visible to this
  // parser, so `Color.RED` and a bare member keep resolving after the entry
  // that declared the enum. A file parse never needs this.
  void seedEnumNames(const std::unordered_set<std::string>& names) {
    enumNames_.insert(names.begin(), names.end());
  }

  // Restores the folded member values and the bare-member index from an
  // earlier REPL entry, so `const X = Color.RED;` and `const X = RED;` keep
  // folding after the entry that declared the enum. `names` above only
  // restores the enum namespace; this restores the constants behind it.
  void seedEnumValues(
      const std::unordered_map<std::string, Value>& values,
      const std::unordered_map<std::string, std::vector<std::string>>& owners) {
    for (const auto& entry : values) enumValues_[entry.first] = entry.second;
    for (const auto& entry : owners) {
      auto& dest = enumMemberOwners_[entry.first];
      for (const std::string& owner : entry.second) {
        if (std::find(dest.begin(), dest.end(), owner) == dest.end()) {
          dest.push_back(owner);
        }
      }
    }
  }

  // Supplies the module's enums to the parser without making the parser depend
  // on the filesystem (PHASE 6.9 across modules). The CLI wires it to a
  // resolver-backed scanner, so `import { Color } from geom;` makes `Color` a
  // type annotation and `geom.Color.RED` a fixed switch label before the
  // compiler loads the module. The returned map is keyed by the module's own
  // enum names; an empty map means the module declares none (or cannot be
  // read here, in which case the compiler reports the real error).
  using EnumScanner =
      std::function<std::unordered_map<std::string, std::vector<EnumMember>>(
          const std::string& modulePath)>;
  void setEnumScanner(EnumScanner scanner) { enumScanner_ = std::move(scanner); }

  // An `interface`/`trait` declaration (PHASE 12.1). Methods are name plus
  // arity; a class that says `implements` must provide each of them. A method
  // may carry a default body, which the parser injects into an implementing
  // class that does not override it.
  struct InterfaceMethodInfo {
    std::string name;
    std::size_t arity = 0;
    bool variadic = false;
    std::vector<Param> params;
    TypeRef returnType;
    StmtPtr body;  // null for an abstract method (`fn f(): T;`)
    bool isAsync = false;
    int line = 1;
    int col = 1;
    DocComment doc;
  };
  struct InterfaceInfo {
    std::string name;
    std::unordered_map<std::string, InterfaceMethodInfo> methods;
    int line = 1;
    int col = 1;
    DocComment doc;
  };

  // Supplies the interfaces a module declares without making the parser depend
  // on the filesystem (PHASE 12.2 across modules). The CLI wires it to a
  // resolver-backed scanner, so an imported interface is a valid
  // `implements` target before the compiler loads its module. The returned map
  // holds only the module's own declarations, not the interfaces it imports.
  using InterfaceScanner =
      std::function<std::unordered_map<std::string, InterfaceInfo>(
          const std::string& modulePath)>;
  void setInterfaceScanner(InterfaceScanner scanner) {
    interfaceScanner_ = std::move(scanner);
  }

  // Supplies the classes a module declares without making the parser depend on
  // the filesystem, so `extends` can name a class imported from another module
  // and the child still learns the parent's fields and method signatures. The
  // returned map holds the module's effective class shapes, keyed by class name.
  using ClassScanner =
      std::function<std::unordered_map<std::string, ClassInfo>(const std::string& modulePath)>;
  void setClassScanner(ClassScanner scanner) { classScanner_ = std::move(scanner); }

  // The shape of one `struct` declaration, as a module hands it to an importer.
  // A struct is compile-time metadata: the fields validate a literal and give
  // the FFI its C layout, and the type-parameter count keeps `Box<int>` a
  // generic application in the importing module.
  struct StructInfo {
    std::vector<StructField> fields;
    std::vector<std::string> typeParams;
  };

  // Supplies the `struct` declarations a module owns without making the parser
  // depend on the filesystem. The CLI wires it to a resolver-backed scanner, so
  // an annotation (`d: Date`) or a literal (`Date { ... }`) written against an
  // imported struct is recognised before the compiler loads the module. The map
  // is keyed by the module's own struct names.
  using StructScanner =
      std::function<std::unordered_map<std::string, StructInfo>(const std::string& modulePath)>;
  void setStructScanner(StructScanner scanner) { structScanner_ = std::move(scanner); }

  // The struct shapes this parse declares, keyed by name, so the module scanner
  // can hand them to an importing module.
  std::unordered_map<std::string, StructInfo> declaredStructFields() const {
    return structFieldDefs_;
  }

  // Supplies the `@interface` declarations a module owns without making the
  // parser depend on the filesystem. The CLI wires it to a resolver-backed
  // scanner, so `@Route` is recognized when `Route` comes from an import, and
  // the use is validated against the provider's fields and defaults. The map is
  // keyed by the module's own annotation names.
  using AnnotationScanner = std::function<std::unordered_map<std::string, AnnotationDeclStmt>(
      const std::string& modulePath)>;
  void setAnnotationScanner(AnnotationScanner scanner) { annotationScanner_ = std::move(scanner); }

  // The failures the probes above recorded, as "<path>:<line>: <error>". A
  // probe swallows a broken module's error, because the compiler reports it
  // when it loads the module; but the parse-time type check runs first, so a
  // name the broken module should have declared is reported here as an unknown
  // type. Naming the failure turns that dead end into a diagnosis.
  using ImportScanLog = std::shared_ptr<const std::vector<std::string>>;
  void setImportScanLog(ImportScanLog log) { importScanLog_ = std::move(log); }

  // Makes class shapes visible to a later REPL entry, so a child may extend a
  // class declared in an earlier entry. The parser keeps them apart from the
  // classes this parse declares, so re-declaring one stays allowed.
  void seedClassInfos(const std::unordered_map<std::string, ClassInfo>& infos) {
    for (const auto& entry : infos) {
      ClassInfo info = entry.second;
      info.resolved = true;
      classInfos_[entry.first] = std::make_shared<ClassInfo>(std::move(info));
      classNames_.insert(entry.first);
    }
  }

  // The effective shape of every class this parse declares, after inheritance
  // and interface defaults have been applied. The module scanner returns it so
  // an importing module sees the same fields and signatures.
  std::unordered_map<std::string, ClassInfo> effectiveClassInfos() const;

  // Makes interfaces visible to a later REPL entry (a declaration or an
  // imported interface). They are not marked as declared in this parse, so a
  // later entry may replace one by re-declaring it.
  void seedInterfaces(const std::unordered_map<std::string, InterfaceInfo>& interfaces) {
    for (const auto& entry : interfaces) interfaces_[entry.first] = entry.second;
  }

  // Every interface visible here, including imported ones. A REPL keeps this
  // map between entries.
  const std::unordered_map<std::string, InterfaceInfo>& visibleInterfaces() const {
    return interfaces_;
  }

  // The interfaces this parse actually declared, so a module scanner returns
  // its own contracts and not the ones it imported.
  std::unordered_map<std::string, InterfaceInfo> declaredInterfaces() const {
    std::unordered_map<std::string, InterfaceInfo> result;
    for (const std::string& name : declaredInterfaceNames_) {
      auto found = interfaces_.find(name);
      if (found != interfaces_.end()) result.emplace(name, found->second);
    }
    return result;
  }

  // Folds an annotation argument or field default to its constant value for the
  // front-end annotations model (`oskel --annotations-json`). Validation already
  // proved the expression folds, so a false answer is an internal inconsistency,
  // never a user error. Constant folding is otherwise private to the parser.
  bool foldAnnotationConstant(const Expr& expr, Value& out) const;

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
  // The documentation comment attached to the token the parser is looking at.
  // `parseStatement` moves it out of the token, and the declaration parser it
  // reaches takes it. Empty when the token has none.
  DocComment currentDoc_;
  DocComment moduleDoc_;
  DocComment takeDoc();
  DocComment takeCurrentDoc();
  // Records a fold-time warning, ignoring an exact duplicate so a const that
  // `resolveTopLevelConsts` retries does not report the same site twice. The
  // seen-set keeps this O(log n) per warning instead of the linear rescan that
  // went quadratic with many overflowing constants.
  void warn(const std::string& message, int line, int col) const {
    if (!warningKeys_.emplace(line, col, message).second) return;
    warnings_.push_back(Warning{message, line, col});
  }

  // Rejects a binding whose name is an enum name: `let Color = ...`,
  // `fn Color`, a parameter or a loop variable would shadow the `Color.RED`
  // namespace, so the qualified form would silently change meaning.
  void rejectEnumNameAsBinding(const Token& name) const;
  // Fold-time warnings (see `warn`). `mutable` because `foldConstant` is const.
  mutable std::vector<Warning> warnings_;
  mutable std::set<std::tuple<int, int, std::string>> warningKeys_;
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
  // Fields of every struct this parse declares. The parser itself only needs the
  // names; the shapes are what a module scanner returns to an importer.
  std::unordered_map<std::string, StructInfo> structFieldDefs_;
  // Names of the `class` types declared during this parse, for the same reason
  // as `declaredStructs_`. A class name is a valid type annotation, so it is
  // kept in `classNames_` (not `structNames_`); a class and a struct may still
  // not share a name, and the two sets are checked against each other in both
  // declaration orders.
  std::unordered_set<std::string> declaredClasses_;
  // Every class shape visible here: this parse's declarations and the classes
  // an import or a REPL entry made visible. `declaredClasses_` above is what
  // this parse actually declared.
  std::unordered_map<std::string, std::shared_ptr<ClassInfo>> classInfos_;
  // Effective shapes of this parse's classes, after inheritance and interface
  // defaults. Filled by `parseProgram` and read by the module scanner.
  std::unordered_map<std::string, ClassInfo> effectiveClasses_;
  ClassScanner classScanner_;
  StructScanner structScanner_;
  std::unordered_map<std::string, InterfaceInfo> interfaces_;
  // Names of the interfaces declared during this parse, so the module scanner
  // can return them without re-exporting the interfaces this module imported.
  std::unordered_set<std::string> declaredInterfaceNames_;
  // A class and the interfaces it claims, validated after the whole module is
  // parsed so an interface may be declared after the class that implements it.
  struct PendingImplementation {
    std::string className;
    std::vector<std::string> interfaceNames;
    std::shared_ptr<ClassInfo> info;
    int line = 1;
    int col = 1;
  };
  std::vector<PendingImplementation> pendingImplementations_;
  void validateInterfaces();
  // `super` is rewritten while a class body is parsed: it becomes the hidden
  // `$super$<parent>` table attached to `self`. These hold the class being
  // parsed so `parsePrimary` can build that node, and are empty outside a class.
  std::string currentClassName_;
  std::string currentClassParent_;
  // Set when the body being parsed mentions `super(...)` or `super.init`; the
  // class parser reads it for `init` to decide whether to insert an automatic
  // parent init call.
  bool currentSuperInitUsed_ = false;
  // Effective class resolution, memoised per parse. The `visiting` set breaks
  // an inheritance cycle with a diagnostic instead of recursing forever.
  ClassInfo resolveClassInfo(const std::string& name, std::unordered_set<std::string>& visiting);
  void expandClassDeclarations(StmtPtr& program);
  void seedImportedClasses(const std::string& module, const std::vector<std::string>& selected,
                           const std::string& alias, bool wildcard);
  // Names of the `class` types visible as type annotations. Pre-scanned in
  // `parseProgram` (like `structNames_`) so an annotation written before the
  // declaration is accepted, and seeded by the REPL across entries.
  std::unordered_set<std::string> classNames_;
  // Names of the `enum` types declared in this source (PHASE 6.9). Pre-scanned
  // in `parseProgram` so `Color.RED` is recognized before the declaration and
  // `Color` is accepted as a type annotation. A binding may not reuse one of
  // these names: the qualified form would become ambiguous.
  std::unordered_set<std::string> enumNames_;
  // The enums actually declared during this parse, so a redeclaration in the
  // same file is caught while a name merely made visible by the pre-scan is
  // not mistaken for one.
  std::unordered_set<std::string> declaredEnums_;
  // `@interface Name { ... }` declarations, keyed by name. The parser validates
  // every use after the whole module is parsed, so a use may precede the
  // declaration. Compile-time metadata only.
  std::unordered_map<std::string, AnnotationDeclStmt> annotationDecls_;
  // Annotation names visible to the whole module, pre-scanned in `parseProgram`
  // so a use written before its `@interface` is still recognized.
  std::unordered_set<std::string> annotationNames_;
  // The annotations actually declared during this parse, for duplicate checks.
  std::unordered_set<std::string> declaredAnnotations_;
  // Annotation names this module declares itself. A plain imported binding
  // never shadows one of them.
  std::unordered_set<std::string> localAnnotationNames_;
  // An imported annotation binding: the module that declares it and the
  // declaration as that module's parser read it.
  struct ImportedAnnotation {
    std::string module;
    AnnotationDeclStmt decl;
  };
  // Imported annotations keyed by the spelling the import makes visible
  // (`Route` for a selective/wildcard import, `routes.Route` for a qualified
  // one). More than one entry for a spelling is an ambiguity the use reports;
  // the last import no longer wins silently.
  std::unordered_map<std::string, std::vector<ImportedAnnotation>> importedAnnotations_;
  // Folded value of every enum member, keyed by its qualified name
  // (`Color.RED`). Used by `foldConstant` so `const X = Color.RED;` folds.
  std::unordered_map<std::string, Value> enumValues_;
  // Every enum that declares a given member name, keyed by the bare name. A
  // bare `RED` folds only when exactly one enum owns it.
  std::unordered_map<std::string, std::vector<std::string>> enumMemberOwners_;
  // Enum names made visible by an import, as opposed to a local declaration.
  // A selective import of one of these names is the import itself, so it is
  // not rejected as "an enum name used as a binding".
  std::unordered_set<std::string> importedEnumNames_;
  // Module enums made visible by an import, resolved before the main parse so
  // a type annotation or a switch label written before the import statement
  // is still accepted (PHASE 6.9 across modules). Null when no scanner is set.
  EnumScanner enumScanner_;
  InterfaceScanner interfaceScanner_;
  AnnotationScanner annotationScanner_;
  // The module paths the import pre-scan probed, in source order, and the
  // probe failures the CLI recorded (see `setImportScanLog`). Both feed the
  // unknown-type error: an `import` is the first thing to check there.
  std::vector<std::string> probedModules_;
  ImportScanLog importScanLog_;
  // Appends a probed path once, so a file that imports the same module twice
  // does not repeat it in the diagnostic.
  void noteProbedModule(const std::string& path);
  // The parenthetical a type error carries: what this file imports, and the
  // first probe failure when there was one. Empty without imports.
  std::string unknownTypeHint() const;
  // Seeds the enums of every top-level import in the token stream. Runs once
  // at the start of `parseProgram`, before any statement is parsed.
  void prescanImportedEnums();
  // Validates every user annotation use after the whole module is parsed: the
  // annotation must be declared, every required field must be supplied, no
  // unknown field may appear, and every value/default must be a compile-time
  // constant assignable to the field's type.
  void validateAnnotations(const Stmt& program) const;
  void validateAnnotationUses(const std::vector<AnnotationUse>& uses) const;
  void validateAnnotationUse(const AnnotationUse& use) const;
  void checkAnnotationValue(const TypeRef& type, const Value& value, const std::string& annotation,
                            const std::string& field, int line, int col) const;

  // `parseProgram` registers a `struct`/`class`/`enum` name before the
  // declaration is reached, so a use written earlier still parses. A
  // declaration that does not have the `keyword Name {` shape cannot be
  // registered, and a use before it would then fail with a message about the
  // use (a `;` where a struct literal was expected) instead of the real
  // problem. This reports the declaration itself. It runs before parsing, so
  // it can only look at the token shape, not at nesting: a declaration inside
  // a block still reaches its own `'struct' is only allowed at the top level`
  // message from `parseStructDecl`.
  void rejectMalformedTypeDeclarations() const;
  // Seeds the enums an import makes visible. `selected` is the selective list
  // (empty for a qualified/wildcard import); `alias` is the qualified binding
  // path (`geom`, `g`, `pkg.geom`), empty for selective/wildcard. A bare enum
  // is visible by its own name; a qualified one by `alias.Enum`. `wildcard`
  // makes every exported enum visible by its own name.
  // Mirrors `seedImportedEnums`: selective and wildcard imports expose the
  // module's struct names bare, a qualified or aliased import exposes them as
  // `<binding>.<Name>`.
  void seedImportedStructs(const std::string& module, const std::vector<std::string>& selected,
                           const std::string& alias, bool wildcard);
  void seedImportedEnums(const std::string& module,
                         const std::vector<std::string>& selected,
                         const std::string& alias, bool wildcard);
  // Seeds the interfaces an import makes visible (PHASE 12.2). The binding
  // rules match `seedImportedEnums`: selective and wildcard imports expose the
  // interface by its own name, a qualified import exposes it as
  // `alias.Interface`.
  void seedImportedInterfaces(const std::string& module,
                              const std::vector<std::string>& selected,
                              const std::string& alias, bool wildcard);
  // Seeds the annotations an import makes visible. The binding rules match
  // `seedImportedEnums`: selective and wildcard imports expose the annotation
  // by its own name, a qualified import as `alias.Annotation`.
  void seedImportedAnnotations(const std::string& module, const std::vector<std::string>& selected,
                               const std::string& alias, bool wildcard);
  // Resolves a use to its declaration, local first and then an imported
  // binding. Throws on an ambiguous spelling. Answers null when nothing
  // declares it (the caller reports the unknown attribute).
  const AnnotationDeclStmt* resolveAnnotationUse(const AnnotationUse& use,
                                                 std::string* module = nullptr) const;
  // The module of an unambiguous imported binding, empty for a local or an
  // ambiguous one. Used to tag the use for `--annotations-json`.
  std::string importedAnnotationModule(const std::string& spelling) const;
  // Registers one visible enum and its members in the parser's folding state.
  // `bare` also makes the members resolvable without the enum prefix.
  void seedEnum(const std::string& visibleName, const std::vector<EnumMember>& members,
                bool bare);
  // True while parseProgram is running at statement level: top-level consts
  // are folded later in resolveTopLevelConsts (after the whole program was
  // parsed), so nested blocks keep folding eagerly during parsing.
  bool atTopLevel_ = false;
  // Number of enclosing `{ ... }` blocks being parsed. `import` is only valid
  // at depth 0 (a program's top level), so an import nested in a block or a
  // function body is rejected at parse time.
  int nestingDepth_ = 0;
  // Number of enclosing `async fn` bodies being parsed. `await` is valid while
  // it is positive; a non-async function or lambda resets it to zero, so
  // `await` cannot cross a function boundary. The program/module top level is
  // accepted separately, through `functionDepth_`.
  int asyncDepth_ = 0;
  // Number of enclosing function bodies (named functions, methods and lambdas),
  // async or not. `await` is allowed at the top level, where this is zero, and
  // inside an `async fn`; it is rejected inside any other function body.
  int functionDepth_ = 0;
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

  // Sets `asyncDepth_` for the duration of a function body and restores the
  // previous value on every exit path, including a `CompileError`. An async
  // function body enters with the current depth plus one; a lambda enters with
  // zero, because `await` cannot cross a lambda boundary.
  class AsyncScope {
   public:
    AsyncScope(int& depth, int value) : depth_(depth), saved_(depth) { depth_ = value; }
    ~AsyncScope() { depth_ = saved_; }
    AsyncScope(const AsyncScope&) = delete;
    AsyncScope& operator=(const AsyncScope&) = delete;

   private:
    int& depth_;
    int saved_;
  };

  // Counts enclosing function bodies so `await` can tell the program's top
  // level (depth zero) from the inside of any function.
  class FunctionScope {
   public:
    explicit FunctionScope(int& depth) : depth_(depth) { ++depth_; }
    ~FunctionScope() { --depth_; }
    FunctionScope(const FunctionScope&) = delete;
    FunctionScope& operator=(const FunctionScope&) = delete;

   private:
    int& depth_;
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

  // Consumes a lone `;` (an empty statement) and rejects the one shape that is
  // never an empty statement: a `;` right after a `}`, where the brace already
  // ended the declaration or the block. Answers whether it consumed anything.
  bool skipEmptyStatement();

  StmtPtr parseStatement();
  StmtPtr parseVarDecl();
  // `@MustUse fn f() ...` (PHASE 6.7.5): `mustUse` is true when an attribute
  // was parsed before the declaration. Attributes are metadata, so they are
  // stored on the node and never reach the bytecode.
  StmtPtr parseFnDecl(AttributeSet attributes = AttributeSet(), bool isAsync = false,
                      bool isExport = false);
  // `native fn name(params): ret;` (PHASE 6.5): a bodyless declaration that
  // binds a name to a host-registered native function.
  StmtPtr parseNativeDecl(AttributeSet attributes = AttributeSet());
  StmtPtr parseExportDecl();
  // One or more `@name` attributes before a declaration (PHASE 6.7.5). The
  // caller has already consumed the `@`.
  AttributeSet parseAttributes();
  // `@MustUse fn f() ...` / `@Route(...) struct S { ... }`: parses the
  // attribute list and then the declaration it annotates.
  StmtPtr parseAttributedDecl();
  // `@interface Name { field: type = default; ... }`: a user annotation
  // declaration. It is compile-time metadata, so it emits no bytecode.
  StmtPtr parseAnnotationDecl();
  // `extern "C" { fn ...; }` or `extern fn ...;` (PHASE 6.6): C declarations.
  StmtPtr parseExternDecl();
  // `asm fn name(params): ret { mnemonic operands; ... }` (PHASE 13). The
  // declaration is a native binding whose body is x86-64 assembly. It is
  // module-level metadata like `native fn` and `extern "C"`: the parser keeps
  // the instructions target-neutral, the AOT backend assembles them and the VM
  // reports that they need a native build.
  StmtPtr parseAsmDecl();
  AsmInstruction parseAsmInstruction();
  AsmOperand parseAsmOperand();
  // One bodyless `fn name(params): ret;` in an `extern` declaration. The caller
  // has already consumed the `fn`.
  FnDeclStmt parseExternFnDecl(DocComment doc = {});
  // `struct Name { field: T; ... }` (PHASE 6.5). A data-only declaration.
  StmtPtr parseStructDecl(std::vector<AnnotationUse> annotations = {});
  // `enum Name { A, B = 5, C }` (PHASE 6.9). Compile-time metadata: each
  // member is an integer constant, resolved to a `LOADK` at its use.
  StmtPtr parseEnumDecl(std::vector<AnnotationUse> annotations = {});
  // `class Name { field: T; ...; fn method(...) { ... } }`. A class is sugar
  // over the map-plus-closures idiom: the parser desugars it into an ordinary
  // top-level constructor function, so no AST node, opcode, compiler or VM
  // change is involved (see the definition).
  StmtPtr parseClassDecl(std::vector<AnnotationUse> annotations = {});
  // `interface Name { fn method(params): ret; ... }` (PHASE 12.1). A bodyless
  // contract; `trait` is accepted as an alias. Emits no bytecode.
  StmtPtr parseInterfaceDecl();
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
  StmtPtr parseMatch();
  // The same construct in expression position (`return match (...) { ... }`).
  ExprPtr parseMatchExpr();
  // The parts both forms share: `(subject) {` and `case PATTERN [| ...] [if
  // GUARD]:`. `parseMatchArmHead` leaves the body to the caller, which decides
  // between a block and an expression.
  ExprPtr parseMatchHead();
  void parseMatchArmHead(MatchArm& arm);
  // A `{` where a value is expected starts a map literal, unless it holds a
  // statement: a map entry has its `:` before the first `;`. Used to report the
  // statement form when a block was written in an expression arm.
  bool looksLikeBlock() const;
  // A `match` pattern (PHASE 6.10.1). `shorthand` is set inside a destructuring
  // pattern, where a bare name binds the value instead of naming a constant.
  PatternPtr parsePattern(bool shorthand = false);
  PatternPtr parseStructPattern(const Token& name);
  PatternPtr parseArrayPattern();
  ExprPtr parsePatternValue();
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
  ExprPtr parseStructLiteralBody(const std::string& typeName, std::vector<TypeRef> typeArgs,
                                 int line, int col);
  // True when the upcoming tokens start a lambda: `x =>` or `(a, b) =>`.
  // The probe runs the real parameter grammar and restores the stream, so a
  // parameter type the annotation accepts (a union, a callback signature, a
  // generic) is recognised without a second copy of that grammar to drift.
  bool atLambda(std::size_t offset = 0);
  // True when a top-level `=>` follows the token at `index` before anything
  // that would close the enclosing expression. Used only after a lambda head
  // failed to parse, to report the head's own error instead of reading it as a
  // parenthesized expression.
  bool arrowAfterHead(std::size_t index) const;
  ExprPtr parseLambda(bool isAsync = false);

  ExprPtr buildString(const Token& token);
  std::vector<Param> parseParams(bool allowBareEllipsis = false, bool* outCVariadic = nullptr);
  // Parses an optional `: <type>` annotation after a name (variable, parameter
  // or return type). Returns an empty TypeRef when no `:` is present. Rejects
  // unknown type names at parse time.
  TypeRef parseTypeAnnotation(bool allowVoid = false);
  // One alternative of a union type (or a whole type when there is no `|`).
  TypeRef parseTypeAlternative(bool allowVoid);
  // `<T, U>` after a `fn` or `struct` name (post-1.0 generics). Adds the names to the
  // current type-parameter scope and returns them in declaration order.
  std::vector<std::string> parseTypeParamList(const std::string& what);
  // `<int, Box<string>>` in a type annotation, struct literal or call. The
  // caller has already consumed nothing; this consumes the angle brackets.
  std::vector<TypeRef> parseTypeArgumentList(const std::string& context);
  // Consumes one `>` and splits a `>>` token when two generic lists close at
  // once (`Box<Box<int>>`), leaving the second `>` for the outer list.
  void consumeTypeArgumentClose();
  // True when `name` is a type parameter in the current declaration.
  bool isTypeParam(const std::string& name) const { return typeParams_.count(name) != 0; }
  // Type parameters visible while parsing one generic declaration. The parser
  // restores the previous set when the declaration ends.
  std::unordered_set<std::string> typeParams_;
  // Arity of every generic struct visible here, so an annotation can reject a
  // missing or extra type argument before the compiler sees it.
  std::unordered_map<std::string, std::size_t> genericStructArities_;
};
