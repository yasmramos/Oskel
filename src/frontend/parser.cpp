#include "frontend/parser.h"

#include <cctype>
#include <limits>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "core/errors.h"

namespace {

// Collects the statements of a block-like node (BlockStmt) for rewriting.
const std::vector<StmtPtr>* blockStatements(const StmtNode& node) {
  if (const auto* block = std::get_if<BlockStmt>(&node)) return &block->stmts;
  return nullptr;
}

// Flattens a member chain `a.b.c` into its dotted spelling. Returns false when
// the base is not a plain variable, so `f().x` and `a[0].x` cannot be mistaken
// for an enum path.
bool flattenMemberPath(const Expr& expr, std::string& out) {
  if (const auto* variable = std::get_if<VariableExpr>(&expr.node)) {
    out = variable->name;
    return true;
  }
  const auto* member = std::get_if<MemberExpr>(&expr.node);
  if (member == nullptr || member->safe) return false;
  std::string base;
  if (!flattenMemberPath(*member->object, base)) return false;
  out = base + "." + member->name;
  return true;
}

// A `case` label is a literal, an integer range, or a signed numeric literal
// (`-1`, `+1`). Anything else (a variable, a call) would not be a fixed value
// to compare the subject against.
bool isCaseLabel(const ExprPtr& label) {
  if (std::holds_alternative<LiteralExpr>(label->node) ||
      std::holds_alternative<RangeExpr>(label->node)) {
    return true;
  }
  const auto* unary = std::get_if<UnaryExpr>(&label->node);
  return unary != nullptr && (unary->op == Tok::Minus || unary->op == Tok::Plus) &&
         std::holds_alternative<LiteralExpr>(unary->operand->node);
}

}  // namespace

// Parse-time resolution of top-level `const` declarations. Runs as a second
// pass over the finished program because `const` values are resolved while
// parsing: a const may legally reference another top-level const declared
// later in the file. The pass hoists top-level consts to the front of the
// program (in source order), folds each const initializer against the table
// of constants recorded so far, normalizes the node to a literal (so every
// backend gets the folded value without repeating the fold) and records the
// result for later references. Consts nested inside functions or blocks keep
// their folded values from the first parse pass and are not hoisted, so
// their scope rules stay honest.
void Parser::resolveTopLevelConsts(StmtPtr& program) {
  const std::vector<StmtPtr>* stmts = blockStatements(program->node);
  if (!stmts) return;
  // Stable partition: every top-level `const` moves to the front (keeping its
  // source order) and the other statements follow in their own source order.
  // A reference to a top-level `const` from another statement (a `var`, a
  // `let`, a call argument) compiles to `GETGLOBAL`, which reads the global
  // the const declaration binds; without the move the read can run before the
  // binding and fail with "undefined variable". The const initializers
  // themselves are folded below, so they never depend on this order.
  std::vector<StmtPtr> reordered;
  reordered.reserve(stmts->size());
  std::vector<StmtPtr> consts;
  std::vector<StmtPtr> rest;
  for (const StmtPtr& stmt : *stmts) {
    const auto* decl = std::get_if<LetStmt>(&stmt->node);
    if (decl && decl->kind == Tok::Const) {
      consts.push_back(stmt);
    } else {
      rest.push_back(stmt);
    }
  }
  if (consts.empty()) return;
  reordered.insert(reordered.end(), consts.begin(), consts.end());
  reordered.insert(reordered.end(), rest.begin(), rest.end());

  // Build the const table. A top-level const initializer may reference
  // another top-level const declared later in the file, so a single
  // sequential pass is not enough: iterate to a fixed point. Declarations
  // whose initializer still depends on an unresolved const are retried once
  // the missing value becomes available; cycles and genuinely non-constant
  // expressions are reported against the first declaration left unresolved.
  struct Pending {
    StmtPtr stmt;
    std::string name;
    std::string lastReason;
  };
  std::vector<Pending> pending;
  for (const StmtPtr& stmt : consts) {
    const auto& decl = std::get<LetStmt>(stmt->node);
    pending.push_back(Pending{stmt, decl.name, "initializer is not a constant expression"});
  }
  bool progressed = true;
  while (!pending.empty() && progressed) {
    progressed = false;
    for (size_t index = 0; index < pending.size();) {
      auto& item = pending[index];
      auto& decl = std::get<LetStmt>(item.stmt->node);
      Value foldedValue;
      std::string reason;
      if (foldConstant(*decl.init, foldedValue, reason)) {
        // Normalize to a literal so backends never re-evaluate the expression.
        decl.init = makeExpr(LiteralExpr{foldedValue}, item.stmt->line, item.stmt->col);
        constValues_[item.name] = std::move(foldedValue);
        pending.erase(pending.begin() + static_cast<long>(index));
        progressed = true;
      } else {
        item.lastReason = std::move(reason);
        ++index;
      }
    }
  }
  if (!pending.empty()) {
    const Pending& first = pending.front();
    throw CompileError{"'const' '" + first.name + "' initializer must be a constant expression: " +
                           first.lastReason,
                       first.stmt->line, first.stmt->col};
  }
  BlockStmt rebuilt{std::move(reordered)};
  program->node = std::move(rebuilt);
}

Parser::TopLevelScope::TopLevelScope(bool& flag, bool value) : flag_(flag), previous_(flag) {
  flag_ = value;
}

Parser::TopLevelScope::~TopLevelScope() { flag_ = previous_; }

DocComment Parser::takeDoc() {
  if (pos_ >= tokens_.size()) return {};
  Token& token = tokens_[pos_];
  if (token.doc.empty()) return {};
  DocComment doc;
  doc.text = std::move(token.doc);
  doc.line = token.docLine;
  doc.col = token.docCol;
  token.doc.clear();
  return doc;
}

DocComment Parser::takeCurrentDoc() {
  DocComment doc = std::move(currentDoc_);
  currentDoc_ = {};
  return doc;
}

StmtPtr Parser::parseProgram() {
  TopLevelScope topLevel(atTopLevel_);
  // A doc comment separated from the first token by a blank line documents the
  // module; one written directly above the first declaration documents that
  // declaration instead.
  if (!tokens_.empty() && !tokens_[0].fileDoc.empty() &&
      tokens_[0].line > tokens_[0].fileDocEndLine + 1) {
    moduleDoc_.text = tokens_[0].fileDoc;
    moduleDoc_.line = tokens_[0].fileDocLine;
    moduleDoc_.col = tokens_[0].fileDocCol;
    if (tokens_[0].doc == moduleDoc_.text) tokens_[0].doc.clear();
  }
  // A `struct` name is visible to the whole module, like a hoisted `fn`, so a
  // literal or an annotation may appear before the declaration. The pre-scan
  // requires the `{` every declaration needs: a malformed `struct Name` must
  // not make `Name { ... }` parse as a literal elsewhere, and the declaration
  // itself reports the missing brace.
  auto declaresType = [&](size_t i, Tok kind) {
    if (i + 2 >= tokens_.size() || tokens_[i].type != kind || tokens_[i + 1].type != Tok::Ident) {
      return false;
    }
    size_t j = i + 2;
    if (kind == Tok::Struct && tokens_[j].type == Tok::Lt) {
      int depth = 0;
      for (; j < tokens_.size(); ++j) {
        if (tokens_[j].type == Tok::Lt) {
          ++depth;
        } else if (tokens_[j].type == Tok::Gt) {
          --depth;
        } else if (tokens_[j].type == Tok::Shr) {
          depth -= 2;
        } else if (tokens_[j].type == Tok::Eof) {
          return false;
        }
        if (depth == 0) {
          ++j;
          break;
        }
      }
    }
    return j < tokens_.size() && tokens_[j].type == Tok::LBrace;
  };
  for (size_t i = 0; i + 2 < tokens_.size(); ++i) {
    if (declaresType(i, Tok::Struct)) {
      structNames_.insert(tokens_[i + 1].lexeme);
      // Remember a generic struct's arity before its declaration is parsed, so
      // an annotation written earlier can still check the argument count.
      if (tokens_[i + 2].type == Tok::Lt) {
        size_t count = 1;
        int depth = 0;
        for (size_t j = i + 2; j < tokens_.size(); ++j) {
          if (tokens_[j].type == Tok::Lt) {
            ++depth;
          } else if (tokens_[j].type == Tok::Gt) {
            --depth;
          } else if (tokens_[j].type == Tok::Shr) {
            depth -= 2;
          } else if (depth == 1 && tokens_[j].type == Tok::Comma) {
            ++count;
          }
          if (depth == 0) break;
        }
        genericStructArities_[tokens_[i + 1].lexeme] = count;
      }
    }
    // A `class` name is visible to the whole module too, so an annotation
    // written before the declaration is still accepted. It is kept apart from
    // `structNames_` so `Name { ... }` stays a struct literal only for a real
    // `struct` (a class is instantiated by calling its name, not with braces).
    // A class may carry `extends`/`implements` before its brace, so the name is
    // taken from the keyword pair rather than requiring `{` at i+2.
    if (tokens_[i].type == Tok::Class && tokens_[i + 1].type == Tok::Ident) {
      classNames_.insert(tokens_[i + 1].lexeme);
    }
    // An `enum` name is visible to the whole module too: `Color.RED` may be
    // written before the declaration, and `Color` is a valid annotation.
    if (declaresType(i, Tok::Enum)) {
      enumNames_.insert(tokens_[i + 1].lexeme);
    }
    // An interface is a type annotation too, and a class may implement one
    // declared later in the file. The contract itself is validated at the end
    // of the parse, but the name must be accepted as a type from the start.
    if ((declaresType(i, Tok::Interface) || declaresType(i, Tok::Trait)) &&
        !(i > 0 && tokens_[i - 1].type == Tok::At)) {
      classNames_.insert(tokens_[i + 1].lexeme);
    }
    // A user annotation is visible to the whole module: `@Route` may precede
    // its `@interface Route` declaration. `interface` is a keyword, so
    // `@interface` is recognized by this three-token sequence.
    if (i + 2 < tokens_.size() && tokens_[i].type == Tok::At &&
        tokens_[i + 1].type == Tok::Interface && tokens_[i + 2].type == Tok::Ident) {
      annotationNames_.insert(tokens_[i + 2].lexeme);
      localAnnotationNames_.insert(tokens_[i + 2].lexeme);
    }
  }
  rejectMalformedTypeDeclarations();
  // Imported enums are visible to the whole module too (PHASE 6.9 across
  // modules), so they are seeded before the first statement is parsed. The
  // compiler registers the same names when it compiles the imports.
  prescanImportedEnums();
  std::vector<StmtPtr> statements;
  int line = peek().line;
  int col = peek().col;
  while (!check(Tok::Eof)) {
    if (match(Tok::Semicolon)) continue;
    statements.push_back(parseStatement());
  }
  auto program = makeStmt(BlockStmt{std::move(statements)}, line, col);
  // Second pass: `const` values are resolved at parse time, so a const may
  // reference another top-level const declared later in the file. Hoisting
  // top-level consts to the front of the program makes their folded values
  // available to every subsequent const initializer. Re-running the pass is
  // idempotent (the parser state was consumed by the first pass).
  validateInterfaces();
  expandClassDeclarations(program);
  resolveTopLevelConsts(program);
  validateAnnotations(*program);
  return program;
}

void Parser::rejectMalformedTypeDeclarations() const {
  // Only a declaration at brace depth 0 is checked: inside a body the
  // declaration is already an error for a different reason, and reporting it
  // here would hide that message. A `{` may also come from a map literal or a
  // function body, so the depth is the only cheap signal the token stream
  // carries.
  int depth = 0;
  for (size_t i = 0; i + 1 < tokens_.size(); ++i) {
    const Token& token = tokens_[i];
    if (token.type == Tok::LBrace) {
      ++depth;
      continue;
    }
    if (token.type == Tok::RBrace) {
      if (depth > 0) --depth;
      continue;
    }
    if (depth != 0) continue;
    const bool isTypeKeyword =
        token.type == Tok::Struct || token.type == Tok::Class || token.type == Tok::Enum;
    if (!isTypeKeyword) continue;
    const char* keyword = token.type == Tok::Struct  ? "struct"
                          : token.type == Tok::Class ? "class"
                                                     : "enum";
    const Token& name = tokens_[i + 1];
    if (name.type != Tok::Ident) {
      throw CompileError{std::string("expected a ") + keyword + " name", name.line, name.col};
    }
    // A class may carry `extends Base` and/or `implements A, b.C` before its
    // body, so the brace is not necessarily the token that follows the name.
    size_t next = i + 2;
    // A generic struct carries `<T, ...>` before its body.
    if (token.type == Tok::Struct && next < tokens_.size() && tokens_[next].type == Tok::Lt) {
      int angle = 0;
      for (; next < tokens_.size(); ++next) {
        if (tokens_[next].type == Tok::Lt) {
          ++angle;
        } else if (tokens_[next].type == Tok::Gt) {
          --angle;
        } else if (tokens_[next].type == Tok::Shr) {
          angle -= 2;
        } else if (tokens_[next].type == Tok::Eof) {
          break;
        }
        if (angle == 0) {
          ++next;
          break;
        }
      }
    }
    if (token.type == Tok::Class && next < tokens_.size() && tokens_[next].type == Tok::Extends) {
      ++next;
      if (next >= tokens_.size() || tokens_[next].type != Tok::Ident) {
        const Token& found = next < tokens_.size() ? tokens_[next] : name;
        throw CompileError{"expected a parent class name after 'extends'", found.line, found.col};
      }
      ++next;
      while (next + 1 < tokens_.size() && tokens_[next].type == Tok::Dot &&
             tokens_[next + 1].type == Tok::Ident) {
        next += 2;
      }
    }
    if (token.type == Tok::Class && next < tokens_.size() &&
        tokens_[next].type == Tok::Implements) {
      ++next;
      while (next < tokens_.size()) {
        if (tokens_[next].type != Tok::Ident) break;
        ++next;
        while (next + 1 < tokens_.size() && tokens_[next].type == Tok::Dot &&
               tokens_[next + 1].type == Tok::Ident) {
          next += 2;
        }
        if (next < tokens_.size() && tokens_[next].type == Tok::Comma) {
          ++next;
          continue;
        }
        break;
      }
    }
    if (next >= tokens_.size() || tokens_[next].type != Tok::LBrace) {
      const Token& found = next < tokens_.size() ? tokens_[next] : name;
      throw CompileError{
          std::string("expected '{' to start the ") + keyword + " body, found " + describe(found),
          found.line, found.col};
    }
  }
}

void Parser::noteProbedModule(const std::string& path) {
  if (std::find(probedModules_.begin(), probedModules_.end(), path) != probedModules_.end()) {
    return;
  }
  probedModules_.push_back(path);
}

std::string Parser::unknownTypeHint() const {
  const bool hasImports = !probedModules_.empty();
  const bool hasFailure = importScanLog_ != nullptr && !importScanLog_->empty();
  if (!hasImports && !hasFailure) return "";
  std::string hint = " (";
  if (hasImports) {
    hint += "this file imports: ";
    const std::size_t shown = std::min<std::size_t>(probedModules_.size(), 3);
    for (std::size_t i = 0; i < shown; ++i) {
      if (i != 0) hint += ", ";
      hint += probedModules_[i];
    }
    if (probedModules_.size() > shown) hint += ", ...";
  }
  if (hasFailure) {
    if (hasImports) hint += "; ";
    hint += "probing the import failed at " + importScanLog_->front();
  }
  return hint + ")";
}

void Parser::prescanImportedEnums() {
  if (!enumScanner_ && !interfaceScanner_ && !classScanner_ && !annotationScanner_) return;
  // Imports are top-level only, so the scan ignores everything inside braces.
  // It reads the import grammar from the token vector instead of consuming the
  // main parser state: the statements are parsed afterwards, in source order.
  int depth = 0;
  for (size_t i = 0; i < tokens_.size(); ++i) {
    const Token& token = tokens_[i];
    if (token.type == Tok::LBrace) {
      ++depth;
      continue;
    }
    if (token.type == Tok::RBrace) {
      if (depth > 0) --depth;
      continue;
    }
    if (depth != 0 || token.type != Tok::Import) continue;
    size_t j = i + 1;
    if (j >= tokens_.size()) break;
    if (tokens_[j].type == Tok::LBrace) {
      // Selective: `import { A, B } from path;`
      ++j;
      std::vector<std::string> names;
      while (j < tokens_.size() && tokens_[j].type != Tok::RBrace) {
        if (tokens_[j].type == Tok::Ident) names.push_back(tokens_[j].lexeme);
        ++j;
      }
      if (j < tokens_.size()) ++j;  // '}'
      if (j < tokens_.size() && tokens_[j].type == Tok::Ident &&
          tokens_[j].lexeme == "from") {
        ++j;
        std::string path;
        if (j < tokens_.size() && tokens_[j].type == Tok::Ident) {
          path = tokens_[j].lexeme;
          ++j;
          while (j + 1 < tokens_.size() && tokens_[j].type == Tok::Dot &&
                 tokens_[j + 1].type == Tok::Ident) {
            path += ".";
            path += tokens_[j + 1].lexeme;
            j += 2;
          }
        }
        if (!path.empty()) {
          noteProbedModule(path);
          seedImportedEnums(path, names, "", false);
          seedImportedStructs(path, names, "", false);
          seedImportedInterfaces(path, names, "", false);
          seedImportedClasses(path, names, "", false);
          seedImportedAnnotations(path, names, "", false);
        }
      }
      i = j;
      continue;
    }
    // Qualified or wildcard: `import path [.* | as alias];`
    std::string path;
    if (tokens_[j].type != Tok::Ident) continue;
    path = tokens_[j].lexeme;
    ++j;
    while (j + 1 < tokens_.size() && tokens_[j].type == Tok::Dot &&
           tokens_[j + 1].type == Tok::Ident) {
      path += ".";
      path += tokens_[j + 1].lexeme;
      j += 2;
    }
    if (j + 1 < tokens_.size() && tokens_[j].type == Tok::Dot &&
        tokens_[j + 1].type == Tok::Star) {
      noteProbedModule(path);
      seedImportedEnums(path, {}, "", true);
      seedImportedStructs(path, {}, "", true);
      seedImportedInterfaces(path, {}, "", true);
      seedImportedClasses(path, {}, "", true);
      seedImportedAnnotations(path, {}, "", true);
      i = j + 1;
      continue;
    }
    noteProbedModule(path);
    std::string alias;
    if (j + 1 < tokens_.size() && tokens_[j].type == Tok::Ident &&
        tokens_[j].lexeme == "as" && tokens_[j + 1].type == Tok::Ident) {
      alias = tokens_[j + 1].lexeme;
      j += 2;
    }
    if (!alias.empty()) {
      seedImportedEnums(path, {}, alias, false);
      seedImportedStructs(path, {}, alias, false);
      seedImportedInterfaces(path, {}, alias, false);
      seedImportedClasses(path, {}, alias, false);
      seedImportedAnnotations(path, {}, alias, false);
    } else {
      seedImportedEnums(path, {}, path, false);
      seedImportedStructs(path, {}, path, false);
      seedImportedInterfaces(path, {}, path, false);
      seedImportedClasses(path, {}, path, false);
      seedImportedAnnotations(path, {}, path, false);
      // `import a.b;` also binds the short name `b` (the compiler does the
      // same), so `b.Enum.MEMBER` is valid as well as `a.b.Enum.MEMBER`.
      const size_t dot = path.rfind('.');
      if (dot != std::string::npos) {
        const std::string shortName = path.substr(dot + 1);
        if (shortName != path.substr(0, path.find('.'))) {
          seedImportedEnums(path, {}, shortName, false);
          seedImportedStructs(path, {}, shortName, false);
          seedImportedInterfaces(path, {}, shortName, false);
          seedImportedClasses(path, {}, shortName, false);
          seedImportedAnnotations(path, {}, shortName, false);
        }
      }
    }
    i = j;
  }
}

void Parser::seedImportedEnums(const std::string& module,
                               const std::vector<std::string>& selected,
                               const std::string& alias, bool wildcard) {
  if (!enumScanner_) return;
  const auto enums = enumScanner_(module);
  if (enums.empty()) return;
  if (!selected.empty()) {
    for (const std::string& name : selected) {
      if (name.empty() || name[0] == '_') continue;
      auto found = enums.find(name);
      if (found != enums.end()) seedEnum(name, found->second, true);
    }
    return;
  }
  if (wildcard) {
    for (const auto& entry : enums) {
      if (entry.first.empty() || entry.first[0] == '_') continue;
      seedEnum(entry.first, entry.second, true);
    }
    return;
  }
  if (!alias.empty()) {
    for (const auto& entry : enums) {
      if (entry.first.empty() || entry.first[0] == '_') continue;
      seedEnum(alias + "." + entry.first, entry.second, false);
    }
  }
}

void Parser::seedImportedStructs(const std::string& module,
                                 const std::vector<std::string>& selected, const std::string& alias,
                                 bool wildcard) {
  if (!structScanner_) return;
  const auto structs = structScanner_(module);
  if (structs.empty()) return;
  // A private (`_`-prefixed) struct is module-internal, so it never becomes a
  // visible name. The check is on the declaration's own name: a qualified
  // binding prefixes the module path, whose first character says nothing.
  auto seedOne = [&](const std::string& visible, const StructInfo& info) {
    if (visible.empty()) return;
    structNames_.insert(visible);
    if (!info.typeParams.empty()) {
      genericStructArities_[visible] = info.typeParams.size();
    }
  };
  if (!selected.empty()) {
    for (const std::string& name : selected) {
      if (name.empty() || name[0] == '_') continue;
      auto found = structs.find(name);
      if (found != structs.end()) seedOne(name, found->second);
    }
    return;
  }
  if (wildcard) {
    for (const auto& entry : structs) {
      if (entry.first.empty() || entry.first[0] == '_') continue;
      seedOne(entry.first, entry.second);
    }
    return;
  }
  if (!alias.empty()) {
    for (const auto& entry : structs) {
      if (entry.first.empty() || entry.first[0] == '_') continue;
      seedOne(alias + "." + entry.first, entry.second);
    }
  }
}

void Parser::seedImportedInterfaces(const std::string& module,
                                    const std::vector<std::string>& selected,
                                    const std::string& alias, bool wildcard) {
  if (!interfaceScanner_) return;
  const auto interfaces = interfaceScanner_(module);
  if (interfaces.empty()) return;
  auto seed = [&](const std::string& visibleName, const InterfaceInfo& info) {
    if (visibleName.empty() || visibleName[0] == '_') return;
    // A declaration in this file owns the name, and the first import that
    // binds a name owns it too, like `seedEnum`.
    if (declaredInterfaceNames_.count(visibleName) != 0) return;
    if (interfaces_.count(visibleName) != 0) return;
    interfaces_[visibleName] = info;
    if (visibleName.find('.') == std::string::npos) classNames_.insert(visibleName);
  };
  if (!selected.empty()) {
    for (const std::string& name : selected) {
      auto found = interfaces.find(name);
      if (found != interfaces.end()) seed(name, found->second);
    }
    return;
  }
  if (wildcard) {
    for (const auto& entry : interfaces) seed(entry.first, entry.second);
    return;
  }
  if (!alias.empty()) {
    for (const auto& entry : interfaces) seed(alias + "." + entry.first, entry.second);
  }
}

void Parser::seedImportedClasses(const std::string& module,
                                 const std::vector<std::string>& selected, const std::string& alias,
                                 bool wildcard) {
  if (!classScanner_) return;
  const auto classes = classScanner_(module);
  if (classes.empty()) return;
  auto seed = [&](const std::string& visibleName, const ClassInfo& info) {
    if (visibleName.empty() || visibleName[0] == '_') return;
    // A class declared in this file owns the name, and the first import that
    // binds a name owns it too, like `seedEnum`.
    if (declaredClasses_.count(visibleName) != 0) return;
    if (classInfos_.count(visibleName) != 0) return;
    ClassInfo shape = info;
    shape.resolved = true;
    classInfos_[visibleName] = std::make_shared<ClassInfo>(std::move(shape));
    classNames_.insert(visibleName);
  };
  if (!selected.empty()) {
    for (const std::string& name : selected) {
      auto found = classes.find(name);
      if (found != classes.end()) seed(name, found->second);
    }
    return;
  }
  if (wildcard) {
    for (const auto& entry : classes) seed(entry.first, entry.second);
    return;
  }
  if (alias.empty()) return;
  // A PascalCase module that exports exactly one class of the same name is a
  // class module: the compiler binds the class itself, so the parser must too
  // (`import modules.Dog; class Puppy extends Dog { ... }`).
  const std::size_t dot = module.rfind('.');
  const std::string last = dot == std::string::npos ? module : module.substr(dot + 1);
  const bool classModule = classes.size() == 1 && classes.count(last) != 0 && !last.empty() &&
                           last[0] >= 'A' && last[0] <= 'Z';
  if (classModule) {
    // A class module is a value, not a namespace; only a single-name binding
    // (its short name or an alias) can name it.
    if (alias.find('.') == std::string::npos) seed(alias, classes.at(last));
    return;
  }
  for (const auto& entry : classes) seed(alias + "." + entry.first, entry.second);
}

void Parser::seedImportedAnnotations(const std::string& module,
                                     const std::vector<std::string>& selected,
                                     const std::string& alias, bool wildcard) {
  if (!annotationScanner_) return;
  const auto annotations = annotationScanner_(module);
  if (annotations.empty()) return;
  auto seed = [&](const std::string& visibleName, const AnnotationDeclStmt& decl) {
    if (visibleName.empty()) return;
    if (decl.name.empty() || decl.name[0] == '_') return;
    if (visibleName.find('.') == std::string::npos &&
        localAnnotationNames_.count(visibleName) != 0) {
      return;
    }
    std::vector<ImportedAnnotation>& bindings = importedAnnotations_[visibleName];
    for (const ImportedAnnotation& existing : bindings) {
      if (existing.module == module && existing.decl.name == decl.name) return;
    }
    bindings.push_back(ImportedAnnotation{module, decl});
    annotationNames_.insert(visibleName);
  };
  if (!selected.empty()) {
    for (const std::string& name : selected) {
      auto found = annotations.find(name);
      if (found != annotations.end()) seed(name, found->second);
    }
    return;
  }
  if (wildcard) {
    for (const auto& entry : annotations) seed(entry.first, entry.second);
    return;
  }
  if (alias.empty()) return;
  for (const auto& entry : annotations) seed(alias + "." + entry.first, entry.second);
}

std::string Parser::importedAnnotationModule(const std::string& spelling) const {
  auto found = importedAnnotations_.find(spelling);
  if (found == importedAnnotations_.end() || found->second.size() != 1) return {};
  return found->second.front().module;
}

const AnnotationDeclStmt* Parser::resolveAnnotationUse(const AnnotationUse& use,
                                                       std::string* module) const {
  if (module != nullptr) module->clear();
  auto local = annotationDecls_.find(use.name);
  if (local != annotationDecls_.end()) return &local->second;
  auto found = importedAnnotations_.find(use.name);
  if (found == importedAnnotations_.end()) return nullptr;
  const ImportedAnnotation* chosen = nullptr;
  for (const ImportedAnnotation& candidate : found->second) {
    if (chosen == nullptr) {
      chosen = &candidate;
      continue;
    }
    if (candidate.module == chosen->module && candidate.decl.name == chosen->decl.name) continue;
    throw CompileError{"ambiguous annotation '@" + use.name + "': declared by modules '" +
                           chosen->module + "' and '" + candidate.module +
                           "'; import one of them with an alias and qualify the use by its "
                           "alias",
                       use.line, use.col};
  }
  if (chosen == nullptr) return nullptr;
  if (module != nullptr) *module = chosen->module;
  return &chosen->decl;
}

void Parser::seedEnum(const std::string& visibleName,
                      const std::vector<EnumMember>& members, bool bare) {
  if (visibleName.empty()) return;
  // A declaration already owns the name: a local enum, struct or class wins
  // over an imported one, exactly like a declared binding wins over an import.
  if (enumNames_.count(visibleName) != 0 || structNames_.count(visibleName) != 0 ||
      classNames_.count(visibleName) != 0) {
    return;
  }
  enumNames_.insert(visibleName);
  importedEnumNames_.insert(visibleName);
  for (const EnumMember& member : members) {
    enumValues_[visibleName + "." + member.name] = Value(member.value);
    if (bare) {
      auto& owners = enumMemberOwners_[member.name];
      if (std::find(owners.begin(), owners.end(), visibleName) == owners.end()) {
        owners.push_back(visibleName);
      }
    }
  }
}

// Signed-overflow predicates for constant folding. The runtime wraps on
// overflow (docs/language.md §2.3), but a `const` whose folded value does not
// fit in an `int` is almost always a mistake, so the parser reports it — the
// same policy it already applies to division by zero and an out-of-range shift
// in a constant expression. All arithmetic is done in unsigned, so the checks
// themselves never overflow.
bool foldOverflowsAdd(int64_t left, int64_t right) {
  const int64_t sum =
      static_cast<int64_t>(static_cast<uint64_t>(left) + static_cast<uint64_t>(right));
  return ((left >= 0) == (right >= 0)) && ((sum >= 0) != (left >= 0));
}
bool foldOverflowsSub(int64_t left, int64_t right) {
  const int64_t diff =
      static_cast<int64_t>(static_cast<uint64_t>(left) - static_cast<uint64_t>(right));
  return ((left >= 0) != (right >= 0)) && ((diff >= 0) != (left >= 0));
}
bool foldOverflowsMul(int64_t left, int64_t right) {
  if (left == 0 || right == 0) return false;
  const bool negative = (left < 0) != (right < 0);
  const uint64_t leftMagnitude =
      left < 0 ? 0ULL - static_cast<uint64_t>(left) : static_cast<uint64_t>(left);
  const uint64_t rightMagnitude =
      right < 0 ? 0ULL - static_cast<uint64_t>(right) : static_cast<uint64_t>(right);
  const uint64_t limit = negative ? (1ULL << 63) : ((1ULL << 63) - 1);
  return leftMagnitude > limit / rightMagnitude;
}

// Binary exponentiation on integers (exponent assumed non-negative), mirroring
// the runtime's `intPow` exactly but also reporting overflow (true). The value
// still wraps like the runtime, so the folded constant is identical to what the
// same expression produces at run time; the flag only drives a warning. The
// loop squares `factor` only while higher exponent bits remain and stops at the
// first overflow, so it stays O(log exponent) even for a huge exponent.
bool foldIntPow(int64_t base, int64_t exponent, int64_t& out) {
  bool overflow = false;
  int64_t result = 1;
  int64_t factor = base;
  int64_t exp = exponent;
  while (exp > 0) {
    if (exp & 1) {
      if (foldOverflowsMul(result, factor)) overflow = true;
      result = static_cast<int64_t>(static_cast<uint64_t>(result) * static_cast<uint64_t>(factor));
    }
    exp >>= 1;
    if (exp > 0) {
      if (foldOverflowsMul(factor, factor)) overflow = true;
      factor = static_cast<int64_t>(static_cast<uint64_t>(factor) * static_cast<uint64_t>(factor));
    }
  }
  out = result;
  return overflow;
}

bool isComparisonOp(Tok op) {
  switch (op) {
    case Tok::EqEq:
    case Tok::BangEq:
    case Tok::Lt:
    case Tok::LtEq:
    case Tok::Gt:
    case Tok::GtEq:
      return true;
    default:
      return false;
  }
}

// Operators that bind tighter than a prefix operator: `**` and the postfix
// forms (`call`, `index`, `.member`, `?.member`, `!!`). Used to decide whether a
// `-9223372036854775808` literal is really the direct operand of the unary minus
// (`-2^63`), or the start of a tighter expression (`-2^63 ** 2` is
// `-(2^63 ** 2)`), where the bare magnitude is out of range.
bool bindsTighterThanUnary(Tok op) {
  switch (op) {
    case Tok::StarStar:
    case Tok::LParen:
    case Tok::LBracket:
    case Tok::Dot:
    case Tok::QuestionDot:
    case Tok::BangBang:
      return true;
    default:
      return false;
  }
}

bool isAssignOp(Tok type) {
  switch (type) {
    case Tok::Eq:
    case Tok::PlusEq:
    case Tok::MinusEq:
    case Tok::StarEq:
    case Tok::SlashEq:
    case Tok::PercentEq:
    case Tok::StarStarEq:
    case Tok::AmpEq:
    case Tok::PipeEq:
    case Tok::CaretEq:
    case Tok::ShlEq:
    case Tok::ShrEq:
    case Tok::AmpAmpEq:
    case Tok::PipePipeEq:
    case Tok::QuestionQuestionEq:
      return true;
    default:
      return false;
  }
}

bool isAssignable(const ExprPtr& expr) {
  if (const auto* member = std::get_if<MemberExpr>(&expr->node)) {
    // `a?.b` is a read-only safe access; it cannot be an assignment target.
    return !member->safe;
  }
  return std::holds_alternative<VariableExpr>(expr->node) ||
         std::holds_alternative<IndexExpr>(expr->node);
}

Parser::Parser(std::vector<Token> tokens, std::string where)
    : tokens_(std::move(tokens)), where_(std::move(where)) {}

void Parser::rejectEnumNameAsBinding(const Token& name) const {
  if (enumNames_.count(name.lexeme) == 0) return;
  throw CompileError{"'" + name.lexeme +
                         "' is an enum name and cannot be used as a variable or function name",
                     name.line, name.col};
}

namespace {
// Maximum nesting depth of the recursive-descent parser. It bounds the C++
// stack a single parse can consume so that a hostile input cannot crash the
// process with a stack overflow. The deepest construct (a nested string
// interpolation, which spawns a sub-parser per level) costs roughly 2 KB of
// stack per level with GCC; the smallest default thread stack we target is
// Windows' 1 MiB, and MSVC's frames are larger than GCC's, so the limit is
// kept well below what a 1 MiB stack could hold at the GCC rate. It stays far
// above any nesting a real program reaches.
constexpr int kMaxParseDepth = 128;
}  // namespace

Parser::DepthGuard::DepthGuard(const Parser& parser) : parser_(parser) {
  if (++parser_.depth_ > kMaxParseDepth) {
    --parser_.depth_;
    parser_.error(parser_.peek(), "expression nesting is too deep");
  }
}

Parser::DepthGuard::~DepthGuard() { --parser_.depth_; }

const Token& Parser::peek(size_t ahead) const {
  size_t index = pos_ + ahead;
  if (index >= tokens_.size()) return tokens_.back();
  return tokens_[index];
}

const Token& Parser::previous() const {
  return pos_ == 0 ? tokens_.front() : tokens_[pos_ - 1];
}

bool Parser::check(Tok type) const { return peek().type == type; }

bool Parser::match(Tok type) {
  if (!check(type)) return false;
  ++pos_;
  return true;
}

const Token& Parser::advance() {
  if (!check(Tok::Eof)) ++pos_;
  return previous();
}

const Token& Parser::consume(Tok type, const std::string& message) {
  if (check(type)) return advance();
  error(peek(), message);
}

std::string Parser::describe(const Token& token) {
  switch (token.type) {
    case Tok::Eof:
      return "end of input";
    case Tok::Ident:
      return "'" + token.lexeme + "'";
    case Tok::Int:
    case Tok::Float:
    case Tok::Double:
      return "'" + token.lexeme + "'";
    case Tok::Str:
      return "a string literal";
    default:
      return "'" + token.lexeme + "'";
  }
}

void Parser::error(const Token& token, const std::string& message) const {
  throw CompileError{message + ", found " + describe(token), token.line, token.col};
}

ExprPtr Parser::parseFullExpression() {
  auto expr = parseExpression();
  match(Tok::Semicolon);
  if (!check(Tok::Eof)) error(peek(), "expected end of input");
  return expr;
}

// ---------------------------------------------------------------- statements

StmtPtr Parser::parseStatement() {
  DepthGuard guard(*this);
  currentDoc_ = takeDoc();
  const Token& token = peek();

  // `name: loop` names the loop for a labeled `break`/`continue`. Only a loop
  // may carry a label; anywhere else the label would have no jump target.
  if (check(Tok::Ident) && peek(1).type == Tok::Colon) {
    const Token& label = advance();
    advance();  // ':'
    StmtPtr body = parseStatement();
    auto attach = [&](auto* loop) {
      if (!loop->label.empty()) {
        throw CompileError{"a loop may have only one label", label.line, label.col};
      }
      loop->label = label.lexeme;
    };
    if (auto* loop = std::get_if<WhileStmt>(&body->node)) {
      attach(loop);
    } else if (auto* loop = std::get_if<DoWhileStmt>(&body->node)) {
      attach(loop);
    } else if (auto* loop = std::get_if<ForStmt>(&body->node)) {
      attach(loop);
    } else if (auto* loop = std::get_if<ForInStmt>(&body->node)) {
      attach(loop);
    } else {
      throw CompileError{"a label must precede a loop", label.line, label.col};
    }
    return body;
  }

  if (match(Tok::Var) || match(Tok::Let) || match(Tok::Const)) return parseVarDecl();
  if (check(Tok::At)) return parseAttributedDecl();
  if (match(Tok::Async)) {
    consume(Tok::Fn, "expected 'fn' after 'async'");
    return parseFnDecl(AttributeSet(), true);
  }
  if (match(Tok::Fn)) return parseFnDecl();
  if (match(Tok::Export)) return parseExportDecl();
  if (match(Tok::Native)) return parseNativeDecl();
  if (match(Tok::Extern)) return parseExternDecl();
  if (match(Tok::Asm)) return parseAsmDecl();
  if (match(Tok::Struct)) return parseStructDecl();
  if (match(Tok::Interface) || match(Tok::Trait)) return parseInterfaceDecl();
  if (match(Tok::Class)) return parseClassDecl();
  if (match(Tok::Enum)) return parseEnumDecl();
  if (match(Tok::If)) return parseIf();
  if (match(Tok::While)) return parseWhile();
  if (match(Tok::Do)) return parseDoWhile();
  if (match(Tok::For)) return parseFor();
  if (match(Tok::Return)) return parseReturn();
  if (match(Tok::Defer)) return parseDefer();
  if (match(Tok::Import)) return parseImport();
  if (match(Tok::Switch)) return parseSwitch();
  if (match(Tok::Match)) return parseMatch();
  if (check(Tok::Case) || check(Tok::Default)) {
    // Thrown directly, not through `error`, so the message matches the other
    // "only allowed here" diagnostics without the trailing ", found ...".
    throw CompileError{"'" + peek().lexeme + "' is only allowed inside a 'switch'", peek().line,
                       peek().col};
  }
  if (match(Tok::Break)) {
    BreakStmt stmt;
    if (check(Tok::Ident)) stmt.label = advance().lexeme;
    consume(Tok::Semicolon, "expected ';' after 'break'");
    return makeStmt(std::move(stmt), token.line, token.col);
  }
  if (match(Tok::Continue)) {
    ContinueStmt stmt;
    if (check(Tok::Ident)) stmt.label = advance().lexeme;
    consume(Tok::Semicolon, "expected ';' after 'continue'");
    return makeStmt(std::move(stmt), token.line, token.col);
  }
  if (check(Tok::LBrace)) return parseBlock();
  return parseExpressionStatement();
}

StmtPtr Parser::parseVarDecl() {
  const Token& keyword = previous();
  DocComment varDoc = takeCurrentDoc();
  // Binding kinds (see LetStmt): `var` is mutable with an optional
  // initializer; `let` is immutable and evaluated at runtime; `const` is
  // immutable and must be initialized with a compile-time constant
  // expression. The parser enforces every rule so downstream phases only
  // need to honor immutability.
  const bool isImmutable = keyword.type != Tok::Var;
  const Token& name = consume(Tok::Ident, "expected a variable name");
  rejectEnumNameAsBinding(name);
  TypeRef type = parseTypeAnnotation();
  ExprPtr init;
  if (match(Tok::Eq)) {
    init = parseExpression();
    // A `const` initializer is folded as soon as it is known, so a later
    // declaration (an `enum` value in particular) can use it. A top-level
    // const may reference another top-level const declared later in the file,
    // so a failed fold there is left for resolveTopLevelConsts, which retries
    // to a fixed point after the whole program is parsed. A nested const has no
    // such second chance: it must fold here.
    if (keyword.type == Tok::Const) {
      Value constantValue;
      std::string reason;
      if (foldConstant(*init, constantValue, reason)) {
        // Normalize the node to a literal so every backend gets the folded
        // value without repeating the fold.
        init = makeExpr(LiteralExpr{constantValue}, keyword.line, keyword.col);
        constValues_[name.lexeme] = constantValue;
      } else if (!atTopLevel_) {
        error(keyword, "'const' initializer must be a constant expression: " + reason);
      }
    }
  } else if (isImmutable) {
    error(peek(), "'" + keyword.lexeme + "' declaration requires a value (use 'var' for a mutable binding)");
  }
  consume(Tok::Semicolon, "expected ';' after variable declaration");
  LetStmt stmt{name.lexeme, std::move(type), std::move(init), keyword.type, -1, DocComment{}};
  stmt.doc = std::move(varDoc);
  return makeStmt(std::move(stmt), keyword.line, keyword.col);
}

// Parses an optional `: <type>` annotation. The type name is an identifier,
// optionally followed by `?` (nullability, used by PHASE 6.5). Unknown type
// names are rejected here so the compiler only ever sees valid ones.
//
// PHASE 6.7.4 adds union types: `T | E | ...` in a type position. Each
// alternative is a known type name or a struct name, and the special name
// `nil` folds into the nullable flag rather than becoming a member, so
// `int | string | nil` is the union `int | string` with `nullable = true` and
// `string | nil` is simply `string?`.
//
// `void` is a return-only annotation (it maps to C's `void` in the FFI, PHASE
// 6.6), so `allowVoid` is true only in the `fn`/`native fn` return position.
TypeRef Parser::parseTypeAnnotation(bool allowVoid) {
  DepthGuard guard(*this);
  if (!match(Tok::Colon)) return TypeRef{};
  // A callback signature (PHASE 6.6): `fn(int, int): int`. `fn` is a keyword,
  // so it cannot be read as an ordinary type name; the parameter and return
  // types are FFI type names. A struct parameter is resolved from its name
  // later; a nested callback is rejected by the FFI signature validation, not
  // here.
  if (match(Tok::Fn)) {
    TypeRef type;
    type.name = "fn";
    consume(Tok::LParen, "expected '(' after 'fn' in a callback type");
    if (!check(Tok::RParen)) {
      while (true) {
        const Token& paramType = consume(Tok::Ident, "expected a parameter type in the callback");
        type.callbackParams.push_back(paramType.lexeme);
        if (!match(Tok::Comma)) break;
      }
    }
    consume(Tok::RParen, "expected ')' to close the callback parameter list");
    TypeRef ret = parseTypeAnnotation(/*allowVoid=*/true);
    type.callbackReturn = ret.name.empty() ? "void" : ret.name;
    return type;
  }

  TypeRef type = parseTypeAlternative(allowVoid);
  // Union: `T | E | ...`. A callback is not a union member, so a `fn(...)`
  // signature (which already consumed its own `: ret`) never reaches here.
  // `nil` is a keyword token, so it is recognized before an alternative is
  // parsed; it folds into the nullable flag instead of becoming a member.
  while (match(Tok::Pipe)) {
    if (match(Tok::Nil)) {
      type.nullable = true;
      continue;
    }
    TypeRef member = parseTypeAlternative(/*allowVoid=*/false);
    if (type.isGeneric() || member.isGeneric()) {
      const Token& where = previous();
      throw CompileError{"a generic type cannot be a union member yet", where.line, where.col};
    }
    if (member.name == type.name ||
        std::find(type.alternatives.begin(), type.alternatives.end(), member.name) !=
            type.alternatives.end()) {
      continue;  // a repeated member is redundant, not an error
    }
    type.alternatives.push_back(member.name);
  }
  if (type.name == "void" && type.isUnion()) {
    const Token& where = previous();
    throw CompileError{"'void' cannot be a member of a union", where.line, where.col};
  }
  return type;
}

// One alternative of a union type (or a whole type when there is no `|`): a
// known type name or a struct name, with an optional `?`. `nil` is accepted as
// a pseudo-name here and folded by the caller.
TypeRef Parser::parseTypeAlternative(bool allowVoid) {
  const Token& typeName = consume(Tok::Ident, "expected a type name after ':'");
  TypeRef type;
  type.name = typeName.lexeme;
  // A qualified type name (`geom.Color`, PHASE 6.9 across modules): the
  // segments name a module and an enum it exports. The compiler resolved the
  // import before this parse, so the dotted name is in `enumNames_` when it is
  // real; an unknown dotted name is still rejected here.
  while (check(Tok::Dot) && peek(1).is(Tok::Ident)) {
    advance();  // '.'
    type.name += ".";
    type.name += advance().lexeme;
  }
  if (type.name == "void" && !allowVoid) {
    // Thrown directly, not through `error`, so the message matches the other
    // "only allowed here" diagnostics without the trailing ", found ...".
    throw CompileError{"'void' is only allowed as a return type", typeName.line,
                       typeName.col};
  }
  // A generic application (`Box<int>`, PHASE 15). The base must be a generic
  // struct visible here; the argument count is checked at the declaration.
  if (check(Tok::Lt)) {
    auto generic = genericStructArities_.find(type.name);
    if (generic == genericStructArities_.end()) {
      throw CompileError{"type '" + type.name + "' is not generic", typeName.line, typeName.col};
    }
    type.typeArgs = parseTypeArgumentList("type '" + type.name + "'");
    if (type.typeArgs.size() != generic->second) {
      throw CompileError{"type '" + type.name + "' expects " + std::to_string(generic->second) +
                             " type argument" + (generic->second == 1 ? "" : "s") + ", got " +
                             std::to_string(type.typeArgs.size()),
                         typeName.line, typeName.col};
    }
  } else if (genericStructArities_.count(type.name) != 0) {
    throw CompileError{"generic struct '" + type.name + "' requires type arguments", typeName.line,
                       typeName.col};
  }
  // A struct name is a valid annotation too (PHASE 6.5): `let p: Point = ...`.
  // A class name is also a valid annotation (it denotes the map an instance is),
  // so the same lookup covers both. An enum name is a compile-time integer type
  // (PHASE 6.9): the value is an `int` at run time, but the name keeps the
  // annotation readable and lets the compiler reject mixing two enums. A type
  // parameter of the declaration being parsed is a type too (PHASE 15).
  if (!isKnownTypeName(type.name) && !isTypeParam(type.name) &&
      structNames_.count(type.name) == 0 && classNames_.count(type.name) == 0 &&
      enumNames_.count(type.name) == 0) {
    // Spelled out rather than through `error`, which appends ", found ...": the
    // hint belongs after the name it explains.
    throw CompileError{"unknown type name, found '" + type.name + "'" + unknownTypeHint(),
                       typeName.line, typeName.col};
  }
  if (match(Tok::Question)) type.nullable = true;
  if (type.name == "void" && type.nullable) {
    throw CompileError{"'void' cannot be nullable", typeName.line, typeName.col};
  }
  return type;
}

// `<T, U>` after a `fn` or `struct` name. Type parameters have no bounds in
// this slice: they are names the body may use as annotations, and a call
// substitutes them. The names join `typeParams_` for the rest of the
// declaration; the caller saves and restores the previous set.
std::vector<std::string> Parser::parseTypeParamList(const std::string& what) {
  std::vector<std::string> params;
  if (!match(Tok::Lt)) return params;
  if (check(Tok::Gt)) {
    error(peek(), "expected a type parameter name");
  }
  while (true) {
    const Token& name = consume(Tok::Ident, "expected a type parameter name");
    if (isKnownTypeName(name.lexeme) || structNames_.count(name.lexeme) != 0 ||
        classNames_.count(name.lexeme) != 0 || enumNames_.count(name.lexeme) != 0) {
      throw CompileError{
          "type parameter '" + name.lexeme + "' in " + what + " conflicts with an existing type",
          name.line, name.col};
    }
    if (typeParams_.count(name.lexeme) != 0) {
      throw CompileError{"duplicate type parameter '" + name.lexeme + "' in " + what, name.line,
                         name.col};
    }
    typeParams_.insert(name.lexeme);
    params.push_back(name.lexeme);
    if (!match(Tok::Comma)) break;
    if (check(Tok::Gt)) error(peek(), "expected a type parameter name after ','");
  }
  consumeTypeArgumentClose();
  return params;
}

std::vector<TypeRef> Parser::parseTypeArgumentList(const std::string& context) {
  consume(Tok::Lt, "expected '<' to start the type arguments");
  std::vector<TypeRef> args;
  if (check(Tok::Gt)) error(peek(), "expected a type argument in " + context);
  while (true) {
    args.push_back(parseTypeAlternative(/*allowVoid=*/false));
    if (!match(Tok::Comma)) break;
    if (check(Tok::Gt)) error(peek(), "expected a type argument after ','");
  }
  consumeTypeArgumentClose();
  return args;
}

void Parser::consumeTypeArgumentClose() {
  if (match(Tok::Gt)) return;
  // The lexer folds `>>` into one shift token. In a type position it closes
  // two generic lists (`Box<Box<int>>`), so keep one `>` for the outer list.
  if (check(Tok::Shr)) {
    Token rest = peek();
    rest.type = Tok::Gt;
    rest.lexeme = ">";
    rest.col += 1;
    tokens_[pos_] = rest;
    return;
  }
  error(peek(), "expected '>' to close the type arguments");
}

// Compile-time constant folding for `const` initializers. Supported:
// literals (int/float/string/bool/nil), references to previously declared
// consts, unary +/-/! and binary arithmetic/comparison over constants.
// Anything else (calls, arrays/maps, non-const variables) is rejected with
// a human-readable reason.
bool Parser::foldConstant(const Expr& expr, Value& out, std::string& reason) const {
  DepthGuard guard(*this);
  // Variant alternatives are addressed by type (never by raw index): the
  // order of ExprNode alternatives changes as nodes are added to the AST.
  if (const auto* lit = std::get_if<LiteralExpr>(&expr.node)) {
    out = lit->value;
    return true;
  }
  if (const auto* var = std::get_if<VariableExpr>(&expr.node)) {
    auto it = constValues_.find(var->name);
    if (it != constValues_.end()) {
      out = it->second;
      return true;
    }
    // A bare enum member is a constant too (PHASE 6.9), as long as exactly one
    // enum declares it. `const X = RED;` folds like `const X = Color.RED;`.
    auto owners = enumMemberOwners_.find(var->name);
    if (owners != enumMemberOwners_.end()) {
      if (owners->second.size() > 1) {
        reason = "ambiguous enum member '" + var->name + "'; write Enum.MEMBER";
        return false;
      }
      auto value = enumValues_.find(owners->second.front() + "." + var->name);
      if (value != enumValues_.end()) {
        out = value->second;
        return true;
      }
    }
    reason = "'" + var->name + "' is not a previously declared 'const'";
    return false;
  }
  if (const auto* member = std::get_if<MemberExpr>(&expr.node)) {
    if (!member->safe) {
      // A member chain that names an enum member is a constant: `Color.RED`
      // locally, `geom.Color.RED` through an import. A qualified chain has a
      // `MemberExpr` object, so the whole path is flattened, not just a
      // `VariableExpr` object.
      std::string path;
      if (flattenMemberPath(expr, path)) {
        auto it = enumValues_.find(path);
        if (it != enumValues_.end()) {
          out = it->second;
          return true;
        }
        const size_t dot = path.rfind('.');
        if (dot != std::string::npos) {
          const std::string owner = path.substr(0, dot);
          if (enumNames_.count(owner) != 0) {
            reason = "enum '" + owner + "' has no member '" + path.substr(dot + 1) + "'";
            return false;
          }
        }
      }
    }
    reason = "member access is not a compile-time constant";
    return false;
  }
  if (const auto* u = std::get_if<UnaryExpr>(&expr.node)) {
    Value operand;
    if (!foldConstant(*u->operand, operand, reason)) return false;
    switch (u->op) {
        case Tok::Bang:
          out = Value(!operand.truthy());
          return true;
        case Tok::Minus:
          if (operand.isInt()) {
            const int64_t value = operand.asInt();
            if (value == INT64_MIN) {
              warn("integer overflow in a constant expression; the value wraps around", u->opLine,
                   u->opCol);
            }
            out = Value(static_cast<int64_t>(0ULL - static_cast<uint64_t>(value)));
            return true;
          }
          if (operand.isFloat()) {
            out = Value::fromFloat(-static_cast<float>(operand.asFloat()));
            return true;
          }
          if (operand.isDouble()) { out = Value(-operand.asDouble()); return true; }
          reason = "unary '-' needs a numeric constant";
          return false;
        case Tok::Plus:
          if (operand.isNumber()) { out = operand; return true; }
          reason = "unary '+' needs a numeric constant";
          return false;
        case Tok::Tilde:
          if (operand.isInt()) { out = Value(~operand.asInt()); return true; }
          reason = "unary '~' needs an integer constant";
          return false;
        default:
          reason = "unsupported unary operator in a constant expression";
          return false;
      }
  }
  if (const auto* bPtr = std::get_if<BinaryExpr>(&expr.node)) {
      const BinaryExpr& b = *bPtr;
      // Short-circuit operators fold their operands and apply the same
      // lazy semantics as the interpreter.
      if (b.op == Tok::AmpAmp || b.op == Tok::PipePipe) {
        Value left;
        if (!foldConstant(*b.lhs, left, reason)) return false;
        const bool takeRight = (b.op == Tok::AmpAmp) ? left.truthy() : !left.truthy();
        if (!takeRight) { out = left; return true; }
        return foldConstant(*b.rhs, out, reason);
      }
      // `a ?? b`: `a` unless it is nil. Only nil triggers the fallback, so a
      // falsy-but-non-nil left side (0, false, "") is folded as-is.
      if (b.op == Tok::QuestionQuestion) {
        Value left;
        if (!foldConstant(*b.lhs, left, reason)) return false;
        if (!left.isNil()) { out = left; return true; }
        return foldConstant(*b.rhs, out, reason);
      }
      Value left;
      Value right;
      if (!foldConstant(*b.lhs, left, reason)) return false;
      if (!foldConstant(*b.rhs, right, reason)) return false;
      // String concatenation of two constant strings.
      if (b.op == Tok::Plus && left.isStr() && right.isStr()) {
        out = Value(left.asStr() + right.asStr());
        return true;
      }
      // Comparisons mirror the interpreter's ordering for numbers, strings
      // and booleans.
      if (isComparisonOp(b.op)) {
        if (b.op == Tok::EqEq) { out = Value(left.equals(right)); return true; }
        if (b.op == Tok::BangEq) { out = Value(!left.equals(right)); return true; }
        bool ordered = false;
        int64_t cmpRank = 0;  // -1: left < right, 0: equal, 1: left > right
        if (left.isNumber() && right.isNumber()) {
          if (left.isInt() && right.isInt()) {
            cmpRank = left.asInt() < right.asInt() ? -1 : (right.asInt() < left.asInt() ? 1 : 0);
          } else {
            cmpRank = left.number() < right.number() ? -1 : (right.number() < left.number() ? 1 : 0);
          }
          ordered = true;
        } else if (left.isStr() && right.isStr()) {
          cmpRank = left.asStr() < right.asStr() ? -1 : (right.asStr() < left.asStr() ? 1 : 0);
          ordered = true;
        } else if (left.isBool() && right.isBool()) {
          cmpRank = (!left.asBool() && right.asBool()) ? -1
                    : ((left.asBool() && !right.asBool()) ? 1 : 0);
          ordered = true;
        }
        if (!ordered) {
          reason = "cannot compare '" + std::string(left.typeName()) + "' with '" +
                   std::string(right.typeName()) + "' in a constant expression";
          return false;
        }
        switch (b.op) {
          case Tok::Lt: out = Value(cmpRank < 0); return true;
          case Tok::LtEq: out = Value(cmpRank <= 0); return true;
          case Tok::Gt: out = Value(cmpRank > 0); return true;
          case Tok::GtEq: out = Value(cmpRank >= 0); return true;
          default: return false;
        }
      }
      // Numeric promotion mirrors the interpreter: int op float -> float.
      if (!left.isNumber() || !right.isNumber()) {
        reason = "arithmetic in a constant expression needs numeric operands";
        return false;
      }
      if (left.isInt() && right.isInt()) {
        const int64_t a = left.asInt();
        const int64_t c = right.asInt();
        // `foldOverflow` records a warning at the operator's position but keeps
        // the wrapped value, so the bytecode is unchanged and the program runs.
        auto foldOverflow = [&]() {
          warn("integer overflow in a constant expression; the value wraps around",
               b.opLine, b.opCol);
        };
        switch (b.op) {
          case Tok::Plus:
            if (foldOverflowsAdd(a, c)) foldOverflow();
            out = Value(static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(c)));
            return true;
          case Tok::Minus:
            if (foldOverflowsSub(a, c)) foldOverflow();
            out = Value(static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(c)));
            return true;
          case Tok::Star:
            if (foldOverflowsMul(a, c)) foldOverflow();
            out = Value(static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(c)));
            return true;
          case Tok::Slash:
            if (c == 0) { reason = "division by zero in a constant expression"; return false; }
            if (a == INT64_MIN && c == -1) { out = Value(a); return true; }
            out = Value(a / c); return true;
          case Tok::Percent:
            if (c == 0) { reason = "division by zero in a constant expression"; return false; }
            if (a == INT64_MIN && c == -1) { out = Value(static_cast<int64_t>(0)); return true; }
            out = Value(a % c); return true;
          case Tok::StarStar: {
            if (c >= 0) {
              int64_t powered = 0;
              if (foldIntPow(a, c, powered)) foldOverflow();
              out = Value(powered);
              return true;
            }
            out = Value(std::pow(static_cast<double>(a), static_cast<double>(c)));
            return true;
          }
          case Tok::Amp: out = Value(a & c); return true;
          case Tok::Pipe: out = Value(a | c); return true;
          case Tok::Caret: out = Value(a ^ c); return true;
          case Tok::Shl:
            if (c < 0 || c > 63) { reason = "shift count must be between 0 and 63"; return false; }
            out = Value(static_cast<int64_t>(static_cast<uint64_t>(a) << static_cast<uint64_t>(c)));
            return true;
          case Tok::Shr:
            if (c < 0 || c > 63) { reason = "shift count must be between 0 and 63"; return false; }
            out = Value(a >> c);
            return true;
          default:
            reason = "unsupported binary operator in a constant expression";
            return false;
        }
      }
      const double a = left.number();
      const double c = right.number();
      // Java-style promotion: int/float -> float, anything with a double -> double.
      const bool asFloat = !left.isDouble() && !right.isDouble();
      auto makeNum = [&](double result) {
        return asFloat ? Value::fromFloat(static_cast<float>(result)) : Value(result);
      };
      switch (b.op) {
        case Tok::Plus: out = makeNum(a + c); return true;
        case Tok::Minus: out = makeNum(a - c); return true;
        case Tok::Star: out = makeNum(a * c); return true;
        case Tok::Slash:
          if (c == 0) { reason = "division by zero in a constant expression"; return false; }
          out = makeNum(a / c); return true;
        case Tok::Percent:
          if (c == 0) { reason = "division by zero in a constant expression"; return false; }
          out = makeNum(std::fmod(a, c)); return true;
        case Tok::StarStar: out = makeNum(std::pow(a, c)); return true;
        default:
          reason = "unsupported binary operator in a constant expression";
          return false;
      }
  }
  reason = "expression is not a compile-time constant";
  return false;
}

StmtPtr Parser::parseAttributedDecl() {
  // `@name` before a declaration (PHASE 6.7.5). `@MustUse` and `@Test` are
  // built in; every other name must be declared with `@interface` in this
  // module. An unknown attribute is rejected rather than ignored, so a typo
  // cannot silently drop a check. Attributes are metadata: they set flags on
  // the declaration and add no bytecode.
  const Token& at = advance();  // '@'
  if (check(Tok::Interface)) return parseAnnotationDecl();
  AttributeSet attributes = parseAttributes();
  if (match(Tok::Async)) {
    if (attributes.test) {
      throw CompileError{"'@Test' cannot be combined with 'async'", at.line, at.col};
    }
    consume(Tok::Fn, "expected 'fn' after 'async'");
    return parseFnDecl(std::move(attributes), true);
  }
  if (match(Tok::Fn)) return parseFnDecl(std::move(attributes));
  if (match(Tok::Let) || match(Tok::Var) || match(Tok::Const)) {
    // `@Public` is the only attribute a value declaration accepts: it exports a
    // `_`-prefixed top-level binding instead of leaving it private.
    if (!attributes.isPublic) {
      error(peek(),
            "an annotation must precede a 'fn', 'async fn', 'native fn', 'struct', 'class' or "
            "'enum' declaration");
    }
    if (attributes.mustUse) error(at, "'@MustUse' applies only to a function");
    if (attributes.deprecation.present) {
      throw CompileError{"'@Deprecated' applies only to a function", at.line, at.col};
    }
    if (attributes.test) {
      throw CompileError{"'@Test' applies only to a function", at.line, at.col};
    }
    if (!attributes.annotations.empty()) {
      throw CompileError{"'@Public' cannot be combined with a user annotation", at.line, at.col};
    }
    if (nestingDepth_ > 0) {
      throw CompileError{"'@Public' is only allowed at the top level of a module", at.line, at.col};
    }
    StmtPtr decl = parseVarDecl();
    std::get<LetStmt>(decl->node).isPublic = true;
    return decl;
  }
  if (match(Tok::Native)) {
    if (attributes.test) {
      throw CompileError{"'@Test' applies only to a function with a body", at.line, at.col};
    }
    return parseNativeDecl(std::move(attributes));
  }
  if (match(Tok::Struct)) {
    if (attributes.mustUse) error(at, "attribute before a struct");
    if (attributes.isPublic) {
      throw CompileError{"'@Public' applies only to a top-level 'fn', 'let', 'var' or 'const'",
                         at.line, at.col};
    }
    if (attributes.deprecation.present) {
      throw CompileError{"'@Deprecated' applies only to a function", at.line, at.col};
    }
    if (attributes.test) {
      throw CompileError{"'@Test' applies only to a function", at.line, at.col};
    }
    return parseStructDecl(std::move(attributes.annotations));
  }
  if (match(Tok::Class)) {
    if (attributes.mustUse) error(at, "attribute before a class");
    if (attributes.isPublic) {
      throw CompileError{"'@Public' applies only to a top-level 'fn', 'let', 'var' or 'const'",
                         at.line, at.col};
    }
    if (attributes.deprecation.present) {
      throw CompileError{"'@Deprecated' applies only to a function", at.line, at.col};
    }
    if (attributes.test) {
      throw CompileError{"'@Test' applies only to a function", at.line, at.col};
    }
    return parseClassDecl(std::move(attributes.annotations));
  }
  if (match(Tok::Enum)) {
    if (attributes.mustUse) error(at, "attribute before an enum");
    if (attributes.isPublic) {
      throw CompileError{"'@Public' applies only to a top-level 'fn', 'let', 'var' or 'const'",
                         at.line, at.col};
    }
    if (attributes.deprecation.present) {
      throw CompileError{"'@Deprecated' applies only to a function", at.line, at.col};
    }
    if (attributes.test) {
      throw CompileError{"'@Test' applies only to a function", at.line, at.col};
    }
    return parseEnumDecl(std::move(attributes.annotations));
  }
  if (attributes.mustUse) error(peek(), "attribute before a non-function");
  if (attributes.isPublic) {
    throw CompileError{"'@Public' applies only to a top-level 'fn', 'let', 'var' or 'const'",
                       at.line, at.col};
  }
  if (attributes.deprecation.present) {
    throw CompileError{"'@Deprecated' applies only to a function", at.line, at.col};
  }
  if (attributes.test) {
    throw CompileError{"'@Test' applies only to a function", at.line, at.col};
  }
  error(peek(),
        "an annotation must precede a 'fn', 'async fn', 'native fn', 'struct', 'class' or "
        "'enum' declaration");
}

// One or more `@name` attributes. The caller has already consumed the first
// `@`. `@MustUse` and `@Test` are built in; a user annotation must have been
// declared with `@interface`. A duplicate annotation is rejected rather than
// merged.
AttributeSet Parser::parseAttributes() {
  AttributeSet attributes;
  for (;;) {
    const Token& name = consume(Tok::Ident, "expected an attribute name after '@'");
    // An imported annotation bound by an alias is spelled with dots
    // (`@routes.Route`); the built-ins are always a bare name.
    std::string spelling = name.lexeme;
    while (match(Tok::Dot)) {
      const Token& part = consume(Tok::Ident, "expected an annotation name after '.'");
      spelling += ".";
      spelling += part.lexeme;
    }
    if (spelling == "Test") {
      if (!atTopLevel_) {
        throw CompileError{"'@Test' is only allowed on a top-level function", name.line, name.col};
      }
      if (check(Tok::LParen)) {
        throw CompileError{"'@Test' does not take arguments", name.line, name.col};
      }
      if (attributes.test) {
        throw CompileError{"annotation '@Test' is applied twice", name.line, name.col};
      }
      attributes.test = true;
    } else if (spelling == "MustUse") {
      if (check(Tok::LParen)) {
        error(peek(), "'@MustUse' does not take arguments");
      }
      attributes.mustUse = true;
    } else if (spelling == "Deprecated") {
      if (attributes.deprecation.present) {
        throw CompileError{"annotation '@Deprecated' is applied twice", name.line, name.col};
      }
      attributes.deprecation.present = true;
      // The one field is Java's `forRemoval`: a boolean, defaulting to false.
      // A named argument keeps room for a future field, and an unknown one is
      // an error so a typo cannot silently downgrade the warning.
      if (match(Tok::LParen)) {
        bool sawForRemoval = false;
        if (!check(Tok::RParen)) {
          for (;;) {
            const Token& field = consume(Tok::Ident, "expected '@Deprecated' field 'forRemoval'");
            if (field.lexeme != "forRemoval") {
              throw CompileError{"unknown '@Deprecated' field '" + field.lexeme +
                                     "'; the only field is 'forRemoval'",
                                 field.line, field.col};
            }
            if (sawForRemoval) {
              throw CompileError{"'@Deprecated' field 'forRemoval' is given twice", field.line,
                                 field.col};
            }
            sawForRemoval = true;
            consume(Tok::Eq, "expected '=' after 'forRemoval'");
            if (match(Tok::True)) {
              attributes.deprecation.forRemoval = true;
            } else if (match(Tok::False)) {
              attributes.deprecation.forRemoval = false;
            } else {
              error(peek(), "'forRemoval' needs 'true' or 'false'");
            }
            if (!match(Tok::Comma)) break;
          }
        }
        consume(Tok::RParen, "expected ')' to close the '@Deprecated' arguments");
      }
    } else if (spelling == "Public") {
      if (check(Tok::LParen)) {
        error(peek(), "'@Public' does not take arguments");
      }
      if (attributes.isPublic) {
        throw CompileError{"annotation '@Public' is applied twice", name.line, name.col};
      }
      attributes.isPublic = true;
    } else if (annotationNames_.count(spelling) != 0) {
      if (!atTopLevel_) {
        throw CompileError{
            "annotation '@" + spelling + "' is only allowed on a top-level declaration", name.line,
            name.col};
      }
      for (const AnnotationUse& existing : attributes.annotations) {
        if (existing.name == spelling) {
          throw CompileError{"annotation '@" + spelling + "' is applied twice", name.line,
                             name.col};
        }
      }
      AnnotationUse use;
      use.name = spelling;
      use.module = importedAnnotationModule(spelling);
      use.line = name.line;
      use.col = name.col;
      if (match(Tok::LParen)) {
        if (!check(Tok::RParen)) {
          for (;;) {
            const Token& argument = consume(Tok::Ident, "expected an annotation field name");
            consume(Tok::Eq, "expected '=' after the annotation field name");
            AnnotationArgument entry;
            entry.name = argument.lexeme;
            entry.line = argument.line;
            entry.col = argument.col;
            entry.value = parseExpression();
            use.arguments.push_back(std::move(entry));
            if (!match(Tok::Comma)) break;
          }
        }
        consume(Tok::RParen, "expected ')' to close the annotation arguments");
      }
      attributes.annotations.push_back(std::move(use));
    } else {
      throw CompileError{"unknown attribute '@" + spelling + "'", name.line, name.col};
    }
    if (!check(Tok::At)) break;
    advance();  // consume the next '@'
  }
  return attributes;
}

// `@interface Name { field: type = default; ... }`. The declaration is
// compile-time metadata: it emits no bytecode and every use is validated after
// the module is parsed (so a use may precede the declaration). The field
// grammar mirrors a `struct` field plus an optional `= default`.
StmtPtr Parser::parseAnnotationDecl() {
  const Token& at = previous();
  DocComment annotationDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    throw CompileError{"'@interface' is only allowed at the top level of a module", at.line,
                       at.col};
  }
  consume(Tok::Interface, "expected 'interface' after '@'");
  const Token& name = consume(Tok::Ident, "expected an annotation name");
  rejectEnumNameAsBinding(name);
  if (name.lexeme == "MustUse" || name.lexeme == "Test" || name.lexeme == "Deprecated" ||
      name.lexeme == "Public") {
    throw CompileError{"'" + name.lexeme + "' is a reserved annotation name", name.line, name.col};
  }
  if (declaredAnnotations_.count(name.lexeme) != 0) {
    throw CompileError{"annotation '" + name.lexeme + "' is already declared", name.line, name.col};
  }
  if (declaredStructs_.count(name.lexeme) != 0 || structNames_.count(name.lexeme) != 0 ||
      declaredClasses_.count(name.lexeme) != 0 || classNames_.count(name.lexeme) != 0 ||
      declaredEnums_.count(name.lexeme) != 0 || enumNames_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as a type", name.line, name.col};
  }
  consume(Tok::LBrace, "expected '{' to start the annotation body");

  AnnotationDeclStmt decl;
  decl.name = name.lexeme;
  std::unordered_set<std::string> seen;
  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the annotation body");
    if (match(Tok::Semicolon)) continue;
    DocComment fieldDoc = takeDoc();
    const Token& field = consume(Tok::Ident, "expected an annotation field name");
    if (!seen.insert(field.lexeme).second) {
      throw CompileError{"duplicate field '" + field.lexeme + "' in annotation '" + decl.name + "'",
                         field.line, field.col};
    }
    StructField entry;
    entry.name = field.lexeme;
    entry.line = field.line;
    entry.col = field.col;
    entry.type = parseTypeAnnotation();
    entry.doc = std::move(fieldDoc);
    if (!entry.type.isPresent()) error(field, "expected a type for the annotation field");
    if (match(Tok::Eq)) entry.initializer = parseExpression();
    decl.fields.push_back(std::move(entry));
    if (!match(Tok::Semicolon) && !check(Tok::RBrace)) {
      error(peek(), "expected ';' or '}' after the annotation field");
    }
  }
  consume(Tok::RBrace, "expected '}' to close the annotation body");
  match(Tok::Semicolon);

  decl.doc = std::move(annotationDoc);
  declaredAnnotations_.insert(decl.name);
  annotationNames_.insert(decl.name);
  localAnnotationNames_.insert(decl.name);
  annotationDecls_[decl.name] = decl;
  return makeStmt(std::move(decl), at.line, at.col);
}

void Parser::validateAnnotations(const Stmt& program) const {
  const auto* block = std::get_if<BlockStmt>(&program.node);
  if (block == nullptr) return;
  for (const StmtPtr& stmt : block->stmts) {
    if (!stmt) continue;
    if (const auto* fn = std::get_if<FnDeclStmt>(&stmt->node)) {
      validateAnnotationUses(fn->annotations);
    } else if (const auto* decl = std::get_if<StructDeclStmt>(&stmt->node)) {
      validateAnnotationUses(decl->annotations);
    } else if (const auto* decl = std::get_if<EnumDeclStmt>(&stmt->node)) {
      validateAnnotationUses(decl->annotations);
    }
  }
  for (const auto& entry : annotationDecls_) {
    for (const StructField& field : entry.second.fields) {
      if (!field.initializer) continue;
      Value value;
      std::string reason;
      if (!foldConstant(*field.initializer, value, reason)) {
        throw CompileError{"default for annotation field '" + entry.first + "." + field.name +
                               "' must be a compile-time constant: " + reason,
                           field.line, field.col};
      }
      checkAnnotationValue(field.type, value, entry.first, field.name, field.line, field.col);
    }
  }
}

bool Parser::foldAnnotationConstant(const Expr& expr, Value& out) const {
  std::string reason;
  return foldConstant(expr, out, reason);
}

void Parser::validateAnnotationUses(const std::vector<AnnotationUse>& uses) const {
  // Two spellings can name the same declaration (`@Route` and `@routes.Route`),
  // so a duplicate is decided on the resolved identity, not on the text.
  std::unordered_set<std::string> seen;
  for (const AnnotationUse& use : uses) {
    std::string module;
    const AnnotationDeclStmt* decl = resolveAnnotationUse(use, &module);
    if (decl == nullptr) continue;  // validateAnnotationUse reports the unknown attribute
    if (!seen.insert(module + "\x1f" + decl->name).second) {
      throw CompileError{"annotation '@" + decl->name + "' is applied twice", use.line, use.col};
    }
  }
  for (const AnnotationUse& use : uses) validateAnnotationUse(use);
}

void Parser::validateAnnotationUse(const AnnotationUse& use) const {
  const AnnotationDeclStmt* resolved = resolveAnnotationUse(use);
  if (resolved == nullptr) {
    throw CompileError{"unknown attribute '@" + use.name + "'", use.line, use.col};
  }
  const AnnotationDeclStmt& decl = *resolved;
  std::unordered_set<std::string> supplied;
  for (const AnnotationArgument& argument : use.arguments) {
    const StructField* field = nullptr;
    for (const StructField& candidate : decl.fields) {
      if (candidate.name == argument.name) {
        field = &candidate;
        break;
      }
    }
    if (field == nullptr) {
      throw CompileError{"annotation '@" + use.name + "' has no field '" + argument.name + "'",
                         argument.line, argument.col};
    }
    if (!supplied.insert(argument.name).second) {
      throw CompileError{
          "annotation '@" + use.name + "' supplies field '" + argument.name + "' twice",
          argument.line, argument.col};
    }
    Value value;
    std::string reason;
    if (!foldConstant(*argument.value, value, reason)) {
      throw CompileError{"value for annotation field '" + use.name + "." + argument.name +
                             "' must be a compile-time constant: " + reason,
                         argument.line, argument.col};
    }
    checkAnnotationValue(field->type, value, use.name, field->name, argument.line, argument.col);
  }
  for (const StructField& field : decl.fields) {
    if (supplied.count(field.name) != 0 || field.initializer) continue;
    throw CompileError{"annotation '@" + use.name + "' requires a value for '" + field.name + "'",
                       use.line, use.col};
  }
}

void Parser::checkAnnotationValue(const TypeRef& type, const Value& value,
                                  const std::string& annotation, const std::string& field, int line,
                                  int col) const {
  if (!type.isPresent() || type.name == "any") return;
  if (value.isNil() && type.nullable) return;
  auto fits = [&](const TypeRef& candidate) {
    if (!candidate.isPresent() || candidate.name == "any") return true;
    if (value.isNil()) return candidate.nullable;
    const std::string actual = value.typeName();
    if (candidate.name == actual) return true;
    if (isIntegerTypeName(candidate.name) && value.isInt()) return true;
    if (candidate.name == "float" && (value.isInt() || value.isFloat())) return true;
    if (candidate.name == "double" && value.isNumber()) return true;
    // An enum member folds to its integer value; the field's declared type
    // keeps the enum identity, so an int literal is accepted here.
    return enumNames_.count(candidate.name) != 0 && value.isInt();
  };
  if (type.isUnion()) {
    for (const std::string& member : type.members()) {
      if (fits(TypeRef{member, false})) return;
    }
  } else if (fits(type)) {
    return;
  }
  const std::string actual = value.isNil() ? "nil" : value.typeName();
  throw CompileError{"cannot use a '" + actual + "' value for annotation field '" + annotation +
                         "." + field + "': the field is '" + describeType(type) + "'",
                     line, col};
}

StmtPtr Parser::parseFnDecl(AttributeSet attributes, bool isAsync, bool isExport) {
  const Token& keyword = previous();
  DocComment fnDoc = takeCurrentDoc();
  if (check(Tok::LParen)) {
    error(peek(),
          "'fn' declares a named function; write an anonymous function as a lambda: "
          "'x => expr' or '(a, b) => expr'");
  }
  const Token& name = consume(Tok::Ident, "expected a function name");
  rejectEnumNameAsBinding(name);
  if (attributes.isPublic && nestingDepth_ > 0) {
    throw CompileError{"'@Public' is only allowed at the top level of a module", name.line,
                       name.col};
  }
  auto savedTypeParams = typeParams_;
  std::vector<std::string> typeParams = parseTypeParamList("fn '" + name.lexeme + "'");
  auto params = parseParams();
  TypeRef returnType = parseTypeAnnotation(/*allowVoid=*/true);
  if (attributes.test) {
    if (!params.empty()) {
      throw CompileError{"a '@Test' function takes no parameters", name.line, name.col};
    }
    if (returnType.isPresent() && returnType.name != "void") {
      throw CompileError{"a '@Test' function must return 'void'", name.line, name.col};
    }
  }
  StmtPtr body;
  {
    // A function body is a hard boundary for `await`: an `async fn` enters with
    // a positive depth, any other function resets it to zero, so `await` inside
    // a non-async function nested in an async one is rejected too.
    FunctionScope function(functionDepth_);
    AsyncScope scope(asyncDepth_, isAsync ? asyncDepth_ + 1 : 0);
    if (check(Tok::Arrow)) {
      const Token& arrow = advance();
      const bool isBlock = check(Tok::LBrace);
      body = parseFunctionBody(arrow);
      // An expression body is a statement of its own and needs a terminator.
      if (isBlock) {
        match(Tok::Semicolon);
      } else {
        consume(Tok::Semicolon, "expected ';' after the function body");
      }
    } else {
      body = parseBlock();
      match(Tok::Semicolon);
    }
  }
  FnDeclStmt decl{};
  decl.name = name.lexeme;
  decl.params = std::move(params);
  decl.returnType = std::move(returnType);
  decl.body = std::move(body);
  decl.mustUse = attributes.mustUse;
  decl.isAsync = isAsync;
  decl.isExport = isExport;
  decl.isPublic = attributes.isPublic;
  decl.isTest = attributes.test;
  decl.deprecation = attributes.deprecation;
  decl.annotations = std::move(attributes.annotations);
  decl.typeParams = std::move(typeParams);
  decl.doc = std::move(fnDoc);
  typeParams_ = std::move(savedTypeParams);
  return makeStmt(std::move(decl), keyword.line, keyword.col);
}

// `native fn name(params): ret;` (PHASE 6.5): a bodyless declaration that binds
// `name` to a native function the host registered (the same registry
// `registerBuiltins` fills). The signature is checked like a normal function
// and the binding is resolved at runtime, so no opcode is added.
//
// Like `struct` and `import`, it is module-level metadata, so it is only
// allowed at the top level. It has no body: a `{ ... }` or `=>` body is
// rejected, and the declaration ends with `;`.
StmtPtr Parser::parseNativeDecl(AttributeSet attributes) {
  const Token& keyword = previous();
  DocComment nativeDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    throw CompileError{"'native fn' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }
  consume(Tok::Fn, "expected 'fn' after 'native'");
  const Token& name = consume(Tok::Ident, "expected a function name");
  rejectEnumNameAsBinding(name);
  auto params = parseParams();
  TypeRef returnType = parseTypeAnnotation(/*allowVoid=*/true);
  if (check(Tok::Arrow) || check(Tok::LBrace)) {
    throw CompileError{"a 'native fn' has no body; it binds to a function the runtime provides",
                       peek().line, peek().col};
  }
  consume(Tok::Semicolon, "expected ';' after the 'native fn' declaration");
  FnDeclStmt decl{};
  decl.name = name.lexeme;
  decl.params = std::move(params);
  decl.returnType = std::move(returnType);
  decl.isNative = true;
  decl.mustUse = attributes.mustUse;
  decl.isPublic = attributes.isPublic;
  decl.deprecation = attributes.deprecation;
  decl.annotations = std::move(attributes.annotations);
  decl.doc = std::move(nativeDoc);
  return makeStmt(std::move(decl), keyword.line, keyword.col);
}

// `export fn name(params): ret { ... }` (PHASE 10.5): a function that is also an
// entry point of a library build, callable from C. It is an ordinary function in
// every other respect, so the parse is `parseFnDecl` with a flag; only the
// module top level is allowed, because an exported name has to be a global the
// object's symbol table can describe.
StmtPtr Parser::parseExportDecl() {
  const Token& keyword = previous();
  if (nestingDepth_ > 0) {
    throw CompileError{"'export fn' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }
  consume(Tok::Fn, "expected 'fn' after 'export'");
  return parseFnDecl(AttributeSet(), /*isAsync=*/false, /*isExport=*/true);
}

// `asm fn name(params): ret { ... }` (PHASE 13): a function whose body is
// x86-64 assembly. The declaration follows the `native fn` path (no bytecode
// body), so it is module-level metadata; the instructions are parsed with the
// ordinary tokens (a mnemonic is an identifier, a register is an identifier, an
// immediate is an integer, a memory operand is `[base+disp]`), which keeps the
// parser free of any target dependency. The AOT backend resolves the names.
StmtPtr Parser::parseAsmDecl() {
  const Token& keyword = previous();
  DocComment asmDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    throw CompileError{"'asm fn' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }
  consume(Tok::Fn, "expected 'fn' after 'asm'");
  const Token& name = consume(Tok::Ident, "expected a function name");
  bool cVariadic = false;
  auto params = parseParams(/*allowBareEllipsis=*/true, &cVariadic);
  TypeRef returnType = parseTypeAnnotation(/*allowVoid=*/true);
  consume(Tok::LBrace, "expected '{' to open the 'asm fn' body");
  std::vector<AsmInstruction> body;
  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the 'asm fn' body");
    if (match(Tok::Semicolon)) continue;
    body.push_back(parseAsmInstruction());
  }
  consume(Tok::RBrace, "expected '}' to close the 'asm fn' body");
  match(Tok::Semicolon);
  FnDeclStmt decl{};
  decl.name = name.lexeme;
  decl.params = std::move(params);
  decl.returnType = std::move(returnType);
  decl.isNative = true;
  decl.isAsm = true;
  decl.cVariadic = cVariadic;
  decl.asmBody = std::move(body);
  decl.doc = std::move(asmDoc);
  return makeStmt(std::move(decl), keyword.line, keyword.col);
}

AsmInstruction Parser::parseAsmInstruction() {
  // `@name:` defines a branch target (PHASE 16.1). The assembler collects every
  // label before it emits the body, so a jump may name one that appears later.
  if (check(Tok::At)) {
    const Token& at = advance();
    const Token& name = consume(Tok::Ident, "expected a label name after '@'");
    consume(Tok::Colon, "expected ':' after the label name");
    AsmInstruction definition;
    definition.label = name.lexeme;
    definition.line = at.line;
    definition.col = at.col;
    return definition;
  }
  // A mnemonic is a word, not necessarily an identifier token: `in` and `int`
  // are keywords of the language, and an assembly body must still be able to
  // spell them. Anything that is not a word (punctuation, a literal) is
  // rejected here; the assembler decides whether the mnemonic is known.
  const Token& mnemonic = advance();
  if (mnemonic.lexeme.empty() || !std::isalpha(static_cast<unsigned char>(mnemonic.lexeme[0]))) {
    error(mnemonic, "expected an assembly mnemonic");
  }
  AsmInstruction instruction;
  instruction.mnemonic = mnemonic.lexeme;
  instruction.line = mnemonic.line;
  instruction.col = mnemonic.col;
  if (!check(Tok::Semicolon)) {
    do {
      instruction.operands.push_back(parseAsmOperand());
    } while (match(Tok::Comma));
  }
  consume(Tok::Semicolon, "expected ';' after an assembly instruction");
  return instruction;
}

AsmOperand Parser::parseAsmOperand() {
  AsmOperand operand;
  if (check(Tok::Ident) && peek(1).is(Tok::LBracket)) {
    const std::string& word = peek().lexeme;
    if (word == "byte")
      operand.width = AsmOperand::Width::Byte;
    else if (word == "word")
      operand.width = AsmOperand::Width::Word;
    else if (word == "dword")
      operand.width = AsmOperand::Width::Dword;
    else if (word == "qword")
      operand.width = AsmOperand::Width::Qword;
    if (operand.width != AsmOperand::Width::None) advance();
  }
  if (match(Tok::At)) {
    const Token& name = consume(Tok::Ident, "expected a label name after '@'");
    operand.kind = AsmOperand::Kind::Label;
    operand.name = name.lexeme;
    return operand;
  }
  if (match(Tok::LBracket)) {
    operand.kind = AsmOperand::Kind::Memory;
    const Token& base = consume(Tok::Ident, "expected a base register in a memory operand");
    operand.base = base.lexeme;
    auto parseDisplacement = [&](bool negative) {
      const Token& value = consume(Tok::Int, "expected a displacement after the sign");
      if (value.intNeedsNegation) error(value, "integer literal is out of range");
      operand.disp = negative ? -value.intValue : value.intValue;
    };
    bool hasIndex = false;
    if (match(Tok::Plus)) {
      if (check(Tok::Ident)) {
        operand.index = advance().lexeme;
        hasIndex = true;
        if (match(Tok::Star)) {
          const Token& value = consume(Tok::Int, "expected an index scale after '*'");
          if (value.intNeedsNegation || value.intValue < 0 ||
              value.intValue > std::numeric_limits<int>::max()) {
            error(value, "index scale is out of range");
          }
          operand.scale = static_cast<int>(value.intValue);
        }
      } else {
        parseDisplacement(false);
      }
    } else if (match(Tok::Minus)) {
      parseDisplacement(true);
    }
    if (hasIndex) {
      if (match(Tok::Plus)) {
        parseDisplacement(false);
      } else if (match(Tok::Minus)) {
        parseDisplacement(true);
      }
    }
    consume(Tok::RBracket, "expected ']' to close a memory operand");
    return operand;
  }
  if (match(Tok::Minus)) {
    const Token& value = consume(Tok::Int, "expected an integer after '-'");
    operand.kind = AsmOperand::Kind::Immediate;
    operand.imm =
        value.intNeedsNegation ? std::numeric_limits<std::int64_t>::min() : -value.intValue;
    return operand;
  }
  if (check(Tok::Int)) {
    const Token& value = advance();
    if (value.intNeedsNegation) error(value, "integer literal is out of range");
    operand.kind = AsmOperand::Kind::Immediate;
    operand.imm = value.intValue;
    return operand;
  }
  if (check(Tok::Ident)) {
    const Token& name = advance();
    operand.kind = AsmOperand::Kind::Register;
    operand.name = name.lexeme;
    return operand;
  }
  error(peek(), "expected a register, an immediate or a memory operand");
}

// `extern "C" { fn name(params): ret; ... }` or `extern fn name(params): ret;`
// (PHASE 6.6). A declaration of C functions. Two spellings are accepted:
//
//   extern "C" { fn sqrt(x: float): float; }   // block: explicit ABI
//   extern fn sqrt(x: float): float;           // single: implicit "C" ABI
//
// Both desugar to the same `ExternBlockStmt`, so hoisting, signature checking
// and the runtime binding are shared and no new AST node or opcode is needed.
// The ABI is a plain string literal (no interpolation): only `"C"` is
// supported. Inside a block each entry is a bodyless `fn ...;`, parsed with the
// same grammar as `native fn` and stored with `isNative` set, so the compiler
// handles it exactly like a top-level `native fn`. Like `import`, `struct` and
// `native fn`, the declaration is module-level metadata: a nested one is a
// compile error, and it emits no bytecode.
StmtPtr Parser::parseExternDecl() {
  const Token& keyword = previous();
  DocComment blockDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    throw CompileError{"'extern' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }

  // `extern fn ...;`: the ABI is implicit, so the declaration is a one-entry
  // block. `fn` cannot start an ABI string, so it is unambiguous.
  if (match(Tok::Fn)) {
    std::vector<FnDeclStmt> decls;
    decls.push_back(parseExternFnDecl(blockDoc));
    ExternBlockStmt block{"C", std::move(decls), DocComment{}};
    block.doc = std::move(blockDoc);
    return makeStmt(std::move(block), keyword.line, keyword.col);
  }

  const Token& abiToken = consume(Tok::Str, "expected an ABI string or 'fn' after 'extern'");
  // A plain string literal has exactly one text part; an interpolated one has
  // an expression part and is meaningless as an ABI name.
  if (abiToken.parts.size() != 1 || abiToken.parts[0].isExpr) {
    throw CompileError{"the 'extern' ABI must be a plain string literal", abiToken.line,
                       abiToken.col};
  }
  const std::string abi = abiToken.parts[0].text;
  if (abi != "C") {
    throw CompileError{"unknown ABI '" + abi + "'; only \"C\" is supported", abiToken.line,
                       abiToken.col};
  }

  // `extern "C" fn foo();`: the explicit ABI with a single declaration, sugar
  // for a one-entry block, exactly like the implicit-ABI `extern fn ...;` form.
  if (match(Tok::Fn)) {
    std::vector<FnDeclStmt> decls;
    decls.push_back(parseExternFnDecl(blockDoc));
    ExternBlockStmt block{abi, std::move(decls), DocComment{}};
    block.doc = std::move(blockDoc);
    return makeStmt(std::move(block), keyword.line, keyword.col);
  }

  consume(Tok::LBrace, "expected '{' after the 'extern' ABI");
  std::vector<FnDeclStmt> decls;
  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the 'extern' block");
    if (match(Tok::Semicolon)) continue;
    DocComment itemDoc = takeDoc();
    // Only bodyless `fn` declarations are valid inside an `extern` block.
    if (!match(Tok::Fn)) {
      error(peek(), "only 'fn' declarations are allowed inside an 'extern' block");
    }
    decls.push_back(parseExternFnDecl(std::move(itemDoc)));
  }
  consume(Tok::RBrace, "expected '}' to close the 'extern' block");

  ExternBlockStmt block{abi, std::move(decls), DocComment{}};
  block.doc = std::move(blockDoc);
  return makeStmt(std::move(block), keyword.line, keyword.col);
}

// One bodyless `fn name(params): ret;` in an `extern` declaration (the caller
// has already consumed the `fn`). Shared by the block and the single-line form,
// so both accept exactly the same grammar and produce the same `FnDeclStmt`.
FnDeclStmt Parser::parseExternFnDecl(DocComment doc) {
  const Token& name = consume(Tok::Ident, "expected a function name");
  rejectEnumNameAsBinding(name);
  bool cVariadic = false;
  auto params = parseParams(/*allowBareEllipsis=*/true, &cVariadic);
  TypeRef returnType = parseTypeAnnotation(/*allowVoid=*/true);
  if (check(Tok::Arrow) || check(Tok::LBrace)) {
    throw CompileError{"an 'extern' declaration has no body; it declares a C function",
                       peek().line, peek().col};
  }
  consume(Tok::Semicolon, "expected ';' after the 'extern' declaration");
  // A Oskel `rest...` collects the arguments into an array, which a C call has
  // no way to pass; the C spelling is a bare `...`, already recorded in
  // `cVariadic`. Rejecting it here keeps the two variadic notions apart.
  for (const Param& param : params) {
    if (param.variadic) {
      throw CompileError{"'" + param.name + "...' collects arguments into an array; a C variadic "
                         "is written as a trailing '...'",
                         name.line, name.col};
    }
  }
  FnDeclStmt decl{};
  decl.name = name.lexeme;
  decl.params = std::move(params);
  decl.returnType = std::move(returnType);
  decl.isNative = true;
  decl.cVariadic = cVariadic;
  decl.doc = std::move(doc);
  return decl;
}

// `struct Name { field: T; other; ... }` (PHASE 6.5). A data-only type: fields
// are separated (and optionally terminated) by ';', and the type annotation is
// optional (`struct P { x: int; y; }`). Declaring a name twice in the same
// struct is an error. The declaration is registered so later annotations and
// literals can refer to it.
StmtPtr Parser::parseStructDecl(std::vector<AnnotationUse> annotations) {
  const Token& keyword = previous();
  DocComment structDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    // Like `import`, a struct is module-level metadata: declaring it inside a
    // block or a function body is rejected, so its shape is the same for every
    // literal in the module.
    throw CompileError{"'struct' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }
  const Token& name = consume(Tok::Ident, "expected a struct name");
  rejectEnumNameAsBinding(name);
  if (declaredStructs_.count(name.lexeme) != 0) {
    throw CompileError{"struct '" + name.lexeme + "' is already declared", name.line, name.col};
  }
  if (declaredClasses_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as a class", name.line,
                       name.col};
  }
  if (annotationNames_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as an annotation", name.line,
                       name.col};
  }
  auto savedTypeParams = typeParams_;
  std::vector<std::string> typeParams = parseTypeParamList("struct '" + name.lexeme + "'");
  consume(Tok::LBrace, "expected '{' to start the struct body");

  StructDeclStmt decl;
  decl.name = name.lexeme;
  decl.typeParams = std::move(typeParams);
  std::unordered_set<std::string> seen;
  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the struct body");
    if (match(Tok::Semicolon)) continue;  // stray separators are harmless
    DocComment fieldDoc = takeDoc();
    const Token& field = consume(Tok::Ident, "expected a field name");
    if (!seen.insert(field.lexeme).second) {
      throw CompileError{
          "duplicate field '" + field.lexeme + "' in struct '" + decl.name + "'", field.line,
          field.col};
    }
    StructField entry;
    entry.name = field.lexeme;
    entry.line = field.line;
    entry.col = field.col;
    entry.type = parseTypeAnnotation();
    entry.doc = std::move(fieldDoc);
    decl.fields.push_back(std::move(entry));
    if (!match(Tok::Semicolon) && !check(Tok::RBrace)) {
      error(peek(), "expected ';' or '}' after the struct field");
    }
  }
  consume(Tok::RBrace, "expected '}' to close the struct body");
  match(Tok::Semicolon);

  decl.annotations = std::move(annotations);
  decl.doc = std::move(structDoc);
  structNames_.insert(decl.name);
  declaredStructs_.insert(decl.name);
  structFieldDefs_[decl.name] = StructInfo{decl.fields, decl.typeParams};
  if (!decl.typeParams.empty()) {
    genericStructArities_[decl.name] = decl.typeParams.size();
  } else {
    // A REPL entry may replace a generic struct with a non-generic one; the
    // arity seeded from the earlier entry must not reject the new annotation.
    genericStructArities_.erase(decl.name);
  }
  typeParams_ = std::move(savedTypeParams);
  return makeStmt(std::move(decl), keyword.line, keyword.col);
}

// `enum Name { A, B = 5, C }` (PHASE 6.9). A scoped set of integer constants.
// The declaration is compile-time metadata: it emits no bytecode, and each
// member is folded here to the `int64_t` the compiler will load at a use.
StmtPtr Parser::parseEnumDecl(std::vector<AnnotationUse> annotations) {
  const Token& keyword = previous();
  DocComment enumDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    throw CompileError{"'enum' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }
  const Token& name = consume(Tok::Ident, "expected an enum name");
  if (declaredEnums_.count(name.lexeme) != 0) {
    throw CompileError{"enum '" + name.lexeme + "' is already declared", name.line, name.col};
  }
  if (declaredStructs_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as a struct", name.line,
                       name.col};
  }
  if (declaredClasses_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as a class", name.line,
                       name.col};
  }
  if (annotationNames_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as an annotation", name.line,
                       name.col};
  }
  consume(Tok::LBrace, "expected '{' to start the enum body");

  EnumDeclStmt decl;
  decl.name = name.lexeme;
  std::unordered_set<std::string> seen;
  int64_t next = 0;
  bool nextOverflows = false;
  // Bare member names are visible while the enum body is parsed, so
  // `B = A + 1` works; the entries are restored after the closing brace so a
  // bare name does not leak into the surrounding const scope.
  std::vector<std::pair<std::string, std::optional<Value>>> savedBare;
  auto restoreBare = [&]() {
    for (auto it = savedBare.rbegin(); it != savedBare.rend(); ++it) {
      if (it->second.has_value()) {
        constValues_[it->first] = *it->second;
      } else {
        constValues_.erase(it->first);
      }
    }
    savedBare.clear();
  };

  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the enum body");
    if (match(Tok::Semicolon)) continue;  // stray separators are harmless
    DocComment memberDoc = takeDoc();
    const Token& member = consume(Tok::Ident, "expected an enum member name");
    if (!seen.insert(member.lexeme).second) {
      throw CompileError{
          "duplicate member '" + member.lexeme + "' in enum '" + decl.name + "'", member.line,
          member.col};
    }
    int64_t value = next;
    if (match(Tok::Eq)) {
      ExprPtr init = parseExpression();
      Value folded;
      std::string reason;
      if (!foldConstant(*init, folded, reason)) {
        throw CompileError{"enum member '" + member.lexeme +
                               "' value must be a constant expression: " + reason,
                           member.line, member.col};
      }
      if (!folded.isInt()) {
        throw CompileError{"enum member '" + member.lexeme + "' value must be an int",
                           member.line, member.col};
      }
      value = folded.asInt();
      nextOverflows = false;
    } else if (nextOverflows) {
      throw CompileError{"enum member '" + member.lexeme + "' value overflows int", member.line,
                         member.col};
    }

    EnumMember entry;
    entry.name = member.lexeme;
    entry.value = value;
    entry.line = member.line;
    entry.col = member.col;
    entry.doc = std::move(memberDoc);
    decl.members.push_back(entry);

    const std::string qualified = decl.name + "." + entry.name;
    enumValues_[qualified] = Value(entry.value);
    enumMemberOwners_[entry.name].push_back(decl.name);
    auto previous = constValues_.find(entry.name);
    savedBare.emplace_back(entry.name,
                           previous == constValues_.end() ? std::nullopt
                                                          : std::optional<Value>(previous->second));
    constValues_[entry.name] = Value(entry.value);

    if (value == INT64_MAX) {
      nextOverflows = true;
    } else {
      next = value + 1;
    }
    if (!match(Tok::Comma) && !check(Tok::RBrace)) {
      error(peek(), "expected ',' or '}' after the enum member");
    }
  }
  consume(Tok::RBrace, "expected '}' to close the enum body");
  match(Tok::Semicolon);
  restoreBare();

  decl.annotations = std::move(annotations);
  decl.doc = std::move(enumDoc);
  enumNames_.insert(decl.name);
  declaredEnums_.insert(decl.name);
  return makeStmt(std::move(decl), keyword.line, keyword.col);
}

StmtPtr Parser::parseFunctionBody(const Token& arrow) {
  if (check(Tok::LBrace)) return parseBlock();
  auto result = parseExpression();
  std::vector<StmtPtr> statements;
  statements.push_back(makeStmt(ReturnStmt{std::move(result)}, arrow.line, arrow.col));
  return makeStmt(BlockStmt{std::move(statements)}, arrow.line, arrow.col);
}

// `class Name { field: T; ...; fn method(params): ret { ... } }`.
//
// A class is sugar over the map-plus-closures idiom the language already has,
// so it adds one token (`class`), no AST node, no opcode and no engine code.
// The parser rewrites the declaration into an ordinary top-level constructor
// function that
//
//   1. builds the instance as a map whose keys are the fields (each nil),
//   2. stores every method as a closure capturing `self` (explicit `self`),
//   3. runs `init` when present, forwarding the constructor arguments,
//   4. returns the instance.
//
// Instantiating is calling the class name (`Point(3, 4)`); there is no `new`.
// The `init` method's parameters are the constructor's parameters, so the
// arity the caller writes is the arity `init` declares. There is no
// inheritance. Because the desugared form is plain Oskel, the VM and the AOT
// backend run it identically with no backend work (docs/language.md §4.8).

// What `init` does to the `self.<field>` targets it writes. `initialized` holds
// the fields written without reading them first; `readFirst` holds the ones a
// compound operator reads before writing (`self.n += 1` on a field that is
// still `nil` faults), which therefore do not initialize the instance. A nested
// function or lambda is not entered: its body runs later, if at all, so an
// assignment there does not initialize the instance being constructed
// (PHASE 6.8.1).
struct SelfWrites {
  std::unordered_set<std::string> initialized;
  std::unordered_set<std::string> readFirst;
};

// `??=` initializes: it falls back to its right operand when the left is nil,
// so it tolerates an unset field. Every other compound reads the previous value
// first and needs one.
static bool initializesField(Tok op) { return op == Tok::Eq || op == Tok::QuestionQuestionEq; }

static void collectSelfWritesInto(const Stmt& stmt, SelfWrites& out) {
  if (const auto* exprStmt = std::get_if<ExprStmt>(&stmt.node)) {
    if (const auto* assign = std::get_if<AssignExpr>(&exprStmt->expr->node)) {
      if (const auto* member = std::get_if<MemberExpr>(&assign->target->node)) {
        if (const auto* self = std::get_if<VariableExpr>(&member->object->node)) {
          if (self->name == "self") {
            auto& set = initializesField(assign->op) ? out.initialized : out.readFirst;
            set.insert(member->name);
          }
        }
      }
    }
    return;
  }
  if (const auto* block = std::get_if<BlockStmt>(&stmt.node)) {
    for (const StmtPtr& child : block->stmts) collectSelfWritesInto(*child, out);
    return;
  }
  if (const auto* branch = std::get_if<IfStmt>(&stmt.node)) {
    collectSelfWritesInto(*branch->thenBranch, out);
    if (branch->elseBranch) collectSelfWritesInto(*branch->elseBranch, out);
    return;
  }
  if (const auto* loop = std::get_if<WhileStmt>(&stmt.node)) {
    collectSelfWritesInto(*loop->body, out);
    return;
  }
  if (const auto* loop = std::get_if<DoWhileStmt>(&stmt.node)) {
    collectSelfWritesInto(*loop->body, out);
    return;
  }
  if (const auto* loop = std::get_if<ForStmt>(&stmt.node)) {
    if (loop->init) collectSelfWritesInto(*loop->init, out);
    collectSelfWritesInto(*loop->body, out);
    return;
  }
  if (const auto* loop = std::get_if<ForInStmt>(&stmt.node)) {
    collectSelfWritesInto(*loop->body, out);
    return;
  }
  if (const auto* sw = std::get_if<SwitchStmt>(&stmt.node)) {
    for (const SwitchCase& branch : sw->cases) {
      if (branch.body) collectSelfWritesInto(*branch.body, out);
    }
    if (sw->defaultBody) collectSelfWritesInto(*sw->defaultBody, out);
    return;
  }
  if (const auto* deferred = std::get_if<DeferStmt>(&stmt.node)) {
    // A deferred block runs when the scope exits, which is still inside `init`.
    collectSelfWritesInto(*deferred->body, out);
  }
}

static SelfWrites collectSelfWrites(const Stmt& stmt) {
  SelfWrites out;
  collectSelfWritesInto(stmt, out);
  return out;
}

StmtPtr Parser::parseInterfaceDecl() {
  const Token& keyword = previous();
  DocComment interfaceDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    throw CompileError{"an interface is only allowed at the top level of a module",
                       keyword.line, keyword.col};
  }
  const Token& name = consume(Tok::Ident, "expected an interface name");
  if (declaredInterfaceNames_.count(name.lexeme) != 0) {
    throw CompileError{"interface '" + name.lexeme + "' is already declared", name.line,
                       name.col};
  }
  if (declaredClasses_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as a class", name.line,
                       name.col};
  }
  if (declaredStructs_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as a struct", name.line,
                       name.col};
  }
  if (annotationNames_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as an annotation", name.line,
                       name.col};
  }
  consume(Tok::LBrace, "expected '{' to start the interface body");
  InterfaceInfo info;
  info.name = name.lexeme;
  info.line = name.line;
  info.col = name.col;
  info.doc = interfaceDoc;
  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the interface body");
    if (match(Tok::Semicolon)) continue;
    DocComment methodDoc = takeDoc();
    const bool isAsync = match(Tok::Async);
    if (isAsync)
      consume(Tok::Fn, "expected 'fn' after 'async'");
    else
      consume(Tok::Fn, "expected 'fn' in an interface body");
    const Token& methodName = consume(Tok::Ident, "expected a method name");
    std::vector<Param> params = parseParams();
    for (const Param& param : params) {
      if (param.name == "self") {
        error(methodName, "'self' is reserved inside an interface method");
      }
    }
    TypeRef returnType = parseTypeAnnotation(/*allowVoid=*/true);
    StmtPtr body;
    if (match(Tok::Semicolon)) {
      // Abstract method: the implementing class must provide it.
    } else if (check(Tok::LBrace)) {
      FunctionScope function(functionDepth_);
      AsyncScope scope(asyncDepth_, isAsync ? asyncDepth_ + 1 : 0);
      const std::string savedClass = currentClassName_;
      const std::string savedParent = currentClassParent_;
      currentClassName_.clear();
      currentClassParent_.clear();
      body = parseBlock();
      currentClassName_ = savedClass;
      currentClassParent_ = savedParent;
      match(Tok::Semicolon);
    } else {
      error(peek(), "expected ';' or a default method body in an interface");
    }
    if (info.methods.count(methodName.lexeme) != 0) {
      throw CompileError{"duplicate method '" + methodName.lexeme + "' in interface '" +
                             name.lexeme + "'",
                         methodName.line, methodName.col};
    }
    InterfaceMethodInfo method;
    method.name = methodName.lexeme;
    method.arity = params.size();
    for (const Param& param : params) method.variadic = method.variadic || param.variadic;
    method.params = std::move(params);
    method.returnType = returnType;
    method.body = std::move(body);
    method.isAsync = isAsync;
    method.line = methodName.line;
    method.col = methodName.col;
    method.doc = std::move(methodDoc);
    info.methods[method.name] = std::move(method);
  }
  consume(Tok::RBrace, "expected '}' to close the interface body");
  match(Tok::Semicolon);
  interfaces_[name.lexeme] = std::move(info);
  declaredInterfaceNames_.insert(name.lexeme);
  // An interface is a valid type annotation, like a class name.
  classNames_.insert(name.lexeme);
  // The declaration is compile-time metadata only.
  return makeStmt(BlockStmt{}, keyword.line, keyword.col);
}

void Parser::validateInterfaces() {
  // A class may implement an interface through a default method its parent
  // gains from another interface. Validate base classes first so those defaults
  // are in the parent's effective shape when the child is checked, even when
  // the parent is declared later in the file.
  auto depth = [this](const PendingImplementation& pending) {
    std::size_t depth = 0;
    std::unordered_set<std::string> seen;
    std::string current = pending.className;
    while (true) {
      if (!seen.insert(current).second) return std::size_t{1} << 20;
      auto found = classInfos_.find(current);
      if (found == classInfos_.end() || found->second->parent.empty()) break;
      current = found->second->parent;
      ++depth;
    }
    return depth;
  };
  std::vector<const PendingImplementation*> ordered;
  ordered.reserve(pendingImplementations_.size());
  for (const PendingImplementation& pending : pendingImplementations_) {
    if (pending.info) ordered.push_back(&pending);
  }
  std::stable_sort(ordered.begin(), ordered.end(),
                   [&](const PendingImplementation* a, const PendingImplementation* b) {
                     return depth(*a) < depth(*b);
                   });

  for (const PendingImplementation* pendingPtr : ordered) {
    const PendingImplementation& pending = *pendingPtr;
    std::unordered_map<std::string, std::string> injectedFrom;
    for (const std::string& interfaceName : pending.interfaceNames) {
      const auto found = interfaces_.find(interfaceName);
      if (found == interfaces_.end()) {
        throw CompileError{"class '" + pending.className + "' implements unknown interface '" +
                               interfaceName + "'",
                           pending.line, pending.col};
      }
      std::vector<const InterfaceMethodInfo*> required;
      for (const auto& entry : found->second.methods) required.push_back(&entry.second);
      std::sort(required.begin(), required.end(),
                [](const InterfaceMethodInfo* a, const InterfaceMethodInfo* b) {
                  return a->name < b->name;
                });
      for (const InterfaceMethodInfo* requirement : required) {
        effectiveClasses_.clear();
        std::unordered_set<std::string> visiting;
        ClassInfo effective = resolveClassInfo(pending.className, visiting);
        const ClassMethodInfo* method = nullptr;
        for (const ClassMethodInfo& candidate : effective.methods) {
          if (candidate.name == requirement->name) {
            method = &candidate;
            break;
          }
        }
        if (method != nullptr) {
          auto injected = injectedFrom.find(requirement->name);
          if (requirement->body && injected != injectedFrom.end() &&
              injected->second != interfaceName) {
            throw CompileError{"class '" + pending.className + "' inherits conflicting default '" +
                                   requirement->name + "' from interfaces '" + injected->second +
                                   "' and '" + interfaceName + "'",
                               pending.line, pending.col};
          }
          if (method->params.size() != requirement->arity) {
            throw CompileError{"method '" + requirement->name + "' of class '" + pending.className +
                                   "' takes " + std::to_string(method->params.size()) +
                                   " argument(s), but interface '" + interfaceName + "' requires " +
                                   std::to_string(requirement->arity),
                               method->line, method->col};
          }
          const bool variadic = !method->params.empty() && method->params.back().variadic;
          if (variadic != requirement->variadic) {
            throw CompileError{"method '" + requirement->name + "' of class '" + pending.className +
                                   "' does not match the variadic signature of interface '" +
                                   interfaceName + "'",
                               method->line, method->col};
          }
          continue;
        }
        if (!requirement->body) {
          throw CompileError{"class '" + pending.className + "' does not implement interface '" +
                                 interfaceName + "': missing method '" + requirement->name + "'",
                             pending.line, pending.col};
        }
        for (const StructField& field : pending.info->fields) {
          if (field.name == requirement->name) {
            throw CompileError{"interface '" + interfaceName + "' default method '" +
                                   requirement->name + "' collides with a field of class '" +
                                   pending.className + "'",
                               field.line, field.col};
          }
        }
        auto injected = injectedFrom.find(requirement->name);
        if (injected != injectedFrom.end() && injected->second != interfaceName) {
          throw CompileError{"class '" + pending.className + "' inherits conflicting default '" +
                                 requirement->name + "' from interfaces '" + injected->second +
                                 "' and '" + interfaceName + "'",
                             pending.line, pending.col};
        }
        ClassMethodInfo methodInfo;
        methodInfo.name = requirement->name;
        methodInfo.params = requirement->params;
        methodInfo.returnType = requirement->returnType;
        methodInfo.body = requirement->body;
        methodInfo.ownerClass = pending.className;
        methodInfo.isAsync = requirement->isAsync;
        methodInfo.line = requirement->line;
        methodInfo.col = requirement->col;
        pending.info->methods.push_back(std::move(methodInfo));
        injectedFrom[requirement->name] = interfaceName;
        effectiveClasses_.clear();
      }
    }
  }
  effectiveClasses_.clear();
}

// Generated helper names. `$` cannot appear in a user identifier, so these
// globals cannot collide with source code. They stay public module names so a
// class imported from another module can reach its parent's builders.
static std::string classBuilderName(const std::string& className, const char* kind) {
  const std::string suffix = std::string("$class$") + kind + "$";
  const std::size_t dot = className.rfind('.');
  if (dot == std::string::npos) return suffix + className;
  return className.substr(0, dot + 1) + suffix + className.substr(dot + 1);
}

static ExprPtr classBuilderExpr(const std::string& className, const char* kind, int line, int col) {
  const std::string name = classBuilderName(className, kind);
  const std::size_t dot = className.rfind('.');
  if (dot == std::string::npos) return makeExpr(VariableExpr{name}, line, col);
  ExprPtr object = makeExpr(VariableExpr{className.substr(0, dot)}, line, col);
  return makeExpr(MemberExpr{std::move(object), name.substr(dot + 1)}, line, col);
}

static ExprPtr classSelf(int line, int col) { return makeExpr(VariableExpr{"self"}, line, col); }

static ExprPtr classNil(int line, int col) { return makeExpr(LiteralExpr{Value()}, line, col); }

static ClassMethodInfo* findClassMethod(std::vector<ClassMethodInfo>& methods,
                                        const std::string& name) {
  for (ClassMethodInfo& method : methods) {
    if (method.name == name) return &method;
  }
  return nullptr;
}

static const ClassMethodInfo* findClassMethod(const std::vector<ClassMethodInfo>& methods,
                                              const std::string& name) {
  for (const ClassMethodInfo& method : methods) {
    if (method.name == name) return &method;
  }
  return nullptr;
}

ClassInfo Parser::resolveClassInfo(const std::string& name,
                                   std::unordered_set<std::string>& visiting) {
  auto cached = effectiveClasses_.find(name);
  if (cached != effectiveClasses_.end()) return cached->second;
  auto found = classInfos_.find(name);
  if (found == classInfos_.end()) {
    throw CompileError{"unknown parent class '" + name + "'", 1, 1};
  }
  if (found->second->resolved) {
    effectiveClasses_[name] = *found->second;
    return *found->second;
  }
  if (!visiting.insert(name).second) {
    throw CompileError{"inheritance cycle through class '" + name + "'", found->second->line,
                       found->second->col};
  }
  const ClassInfo& own = *found->second;
  ClassInfo result;
  result.name = own.name;
  result.parent = own.parent;
  result.line = own.line;
  result.col = own.col;
  result.doc = own.doc;

  if (own.parent.empty()) {
    result.fields = own.fields;
    result.methods = own.methods;
    result.interfaces = own.interfaces;
  } else {
    if (classInfos_.find(own.parent) == classInfos_.end()) {
      throw CompileError{"class '" + own.name + "' extends unknown class '" + own.parent + "'",
                         own.line, own.col};
    }
    ClassInfo base = resolveClassInfo(own.parent, visiting);
    result.fields = base.fields;
    for (const StructField& field : own.fields) {
      for (const StructField& inherited : result.fields) {
        if (inherited.name == field.name) {
          throw CompileError{"field '" + field.name + "' of class '" + own.name +
                                 "' is already declared by its parent '" + own.parent + "'",
                             field.line, field.col};
        }
      }
      result.fields.push_back(field);
    }
    result.methods = base.methods;
    for (const ClassMethodInfo& method : own.methods) {
      ClassMethodInfo* overridden = findClassMethod(result.methods, method.name);
      if (overridden != nullptr) {
        if (method.name != "init") {
          if (method.params.size() != overridden->params.size() ||
              (method.params.empty() ? false : method.params.back().variadic) !=
                  (overridden->params.empty() ? false : overridden->params.back().variadic)) {
            throw CompileError{"method '" + method.name + "' of class '" + own.name +
                                   "' must have the same arity as the method it overrides in '" +
                                   own.parent + "'",
                               method.line, method.col};
          }
          if (method.isAsync != overridden->isAsync) {
            throw CompileError{"method '" + method.name + "' of class '" + own.name + "' must " +
                                   (overridden->isAsync ? "be" : "not be") +
                                   " async to override '" + own.parent + "." + method.name + "'",
                               method.line, method.col};
          }
        }
        *overridden = method;
      } else {
        result.methods.push_back(method);
      }
    }
    result.interfaces = base.interfaces;
    for (const std::string& interfaceName : own.interfaces) {
      if (std::find(result.interfaces.begin(), result.interfaces.end(), interfaceName) ==
          result.interfaces.end()) {
        result.interfaces.push_back(interfaceName);
      }
    }
    result.ancestors.push_back(own.parent);
    for (const std::string& ancestor : base.ancestors) {
      if (std::find(result.ancestors.begin(), result.ancestors.end(), ancestor) ==
          result.ancestors.end()) {
        result.ancestors.push_back(ancestor);
      }
    }
  }

  // A field and a method cannot share a name across the hierarchy: both are
  // keys of the instance map, and the parent's method would disappear under the
  // child's field (or the reverse).
  for (const StructField& field : result.fields) {
    if (findClassMethod(result.methods, field.name) != nullptr) {
      throw CompileError{"'" + field.name + "' is both a field and a method in the hierarchy of '" +
                             own.name + "'",
                         field.line, field.col};
    }
  }

  visiting.erase(name);
  result.resolved = true;
  effectiveClasses_[name] = result;
  return result;
}

static StmtPtr makeClassLet(const std::string& name, ExprPtr init, int line, int col) {
  LetStmt binding;
  binding.name = name;
  binding.kind = Tok::Let;
  binding.init = std::move(init);
  return makeStmt(std::move(binding), line, col);
}

static StmtPtr makeClassAssign(const std::string& object, const std::string& member, ExprPtr value,
                               int line, int col) {
  AssignExpr assign;
  assign.target =
      makeExpr(MemberExpr{makeExpr(VariableExpr{object}, line, col), member}, line, col);
  assign.op = Tok::Eq;
  assign.value = std::move(value);
  assign.opLine = line;
  assign.opCol = col;
  return makeStmt(ExprStmt{makeExpr(std::move(assign), line, col)}, line, col);
}

static StmtPtr makeClassReturn(const std::string& name, int line, int col) {
  return makeStmt(ReturnStmt{makeExpr(VariableExpr{name}, line, col)}, line, col);
}

// `fn $class$fields$Name() { ... }`: builds the effective field map, evaluating
// each default in the module that declared it. A child calls its parent's
// builder, so an imported parent's defaults keep their original scope.
static StmtPtr makeFieldBuilder(const ClassInfo& own, const std::string& parent,
                                const std::string& builderName, int line, int col) {
  std::vector<StmtPtr> body;
  if (parent.empty()) {
    // The instance map is a literal with one entry per field, so the compiler
    // passes its size to NEWTABLE and the map allocates its block once instead
    // of growing on the first insert. The count is a capacity hint: the VM
    // ignores it and the length still starts at zero.
    MapExpr fields;
    for (const StructField& field : own.fields) {
      MapEntry entry;
      entry.literalKey = field.name;
      entry.value = field.initializer ? field.initializer : classNil(field.line, field.col);
      fields.entries.push_back(std::move(entry));
    }
    body.push_back(makeClassLet("$fields", makeExpr(std::move(fields), line, col), line, col));
  } else {
    CallExpr call;
    call.callee = classBuilderExpr(parent, "fields", line, col);
    body.push_back(makeClassLet("$fields", makeExpr(std::move(call), line, col), line, col));
    for (const StructField& field : own.fields) {
      body.push_back(makeClassAssign("$fields", field.name,
                                     field.initializer ? field.initializer : classNil(line, col),
                                     field.line, field.col));
    }
  }
  body.push_back(makeClassReturn("$fields", line, col));
  FnDeclStmt fn;
  fn.name = builderName;
  fn.body = makeStmt(BlockStmt{std::move(body)}, line, col);
  return makeStmt(std::move(fn), line, col);
}

// `fn $class$methods$Name(self) { ... }`: clones the parent method table (so an
// inherited method stays callable and overridable) and attaches it under the
// hidden `$super$<parent>` key used by `super`.
static StmtPtr makeMethodBuilder(const ClassInfo& own, const std::string& parent,
                                 const std::string& builderName, int line, int col) {
  std::vector<StmtPtr> body;
  if (parent.empty()) {
    body.push_back(makeClassLet("$methods", makeExpr(MapExpr{}, line, col), line, col));
  } else {
    CallExpr parentCall;
    parentCall.callee = classBuilderExpr(parent, "methods", line, col);
    parentCall.args.push_back(classSelf(line, col));
    body.push_back(makeClassLet("$super", makeExpr(std::move(parentCall), line, col), line, col));
    CallExpr clone;
    clone.callee =
        makeExpr(MemberExpr{makeExpr(VariableExpr{"$super"}, line, col), "clone"}, line, col);
    body.push_back(makeClassLet("$methods", makeExpr(std::move(clone), line, col), line, col));
    body.push_back(makeClassAssign("$methods", "$super$" + parent,
                                   makeExpr(VariableExpr{"$super"}, line, col), line, col));
  }
  for (const ClassMethodInfo& method : own.methods) {
    LambdaExpr lambda;
    lambda.params = method.params;
    lambda.body = method.body;
    lambda.name = own.name + "." + method.name;
    lambda.returnType = method.returnType;
    lambda.ownerClass = method.ownerClass;
    lambda.isAsync = method.isAsync;
    body.push_back(makeClassAssign("$methods", method.name,
                                   makeExpr(std::move(lambda), method.line, method.col),
                                   method.line, method.col));
  }
  body.push_back(makeClassReturn("$methods", line, col));
  FnDeclStmt fn;
  fn.name = builderName;
  fn.params.push_back(Param{"self", TypeRef{}, false});
  fn.body = makeStmt(BlockStmt{std::move(body)}, line, col);
  return makeStmt(std::move(fn), line, col);
}

void Parser::expandClassDeclarations(StmtPtr& program) {
  if (!program) return;
  auto* block = std::get_if<BlockStmt>(&program->node);
  if (!block) return;
  std::vector<StmtPtr> expanded;
  expanded.reserve(block->stmts.size() * 3);
  for (StmtPtr& child : block->stmts) {
    if (!child) continue;
    auto* fn = std::get_if<FnDeclStmt>(&child->node);
    if (fn == nullptr || !fn->isClassConstructor || !fn->classInfo) {
      expanded.push_back(std::move(child));
      continue;
    }
    const std::string className = fn->name;
    auto ownIt = classInfos_.find(className);
    if (ownIt == classInfos_.end()) {
      throw CompileError{"class '" + className + "' lost its declaration", child->line, child->col};
    }
    std::unordered_set<std::string> visiting;
    ClassInfo effective = resolveClassInfo(className, visiting);
    const ClassInfo& own = *ownIt->second;
    const std::string parent = effective.parent;
    const int line = child->line;
    const int col = child->col;

    expanded.push_back(
        makeFieldBuilder(own, parent, classBuilderName(className, "fields"), line, col));
    expanded.push_back(
        makeMethodBuilder(own, parent, classBuilderName(className, "methods"), line, col));

    // Effective `init`: the child's own, or the nearest inherited one.
    const ClassMethodInfo* init = findClassMethod(effective.methods, "init");
    const ClassMethodInfo* ownInit = findClassMethod(own.methods, "init");
    const ClassMethodInfo* parentInit = nullptr;
    // Keep the resolved shape alive for as long as `parentInit` points into it.
    ClassInfo parentShape;
    if (!parent.empty()) {
      // The effective parent shape carries an inherited `init`, so a child of a
      // class that did not declare one still sees the grandparent's signature.
      parentShape = resolveClassInfo(parent, visiting);
      parentInit = findClassMethod(parentShape.methods, "init");
    }

    if (ownInit != nullptr && parentInit == nullptr && ownInit->callsSuperInit) {
      throw CompileError{
          "class '" + className + "' calls 'super' but its parent '" + parent + "' has no 'init'",
          ownInit->line, ownInit->col};
    }
    if (ownInit != nullptr && parentInit != nullptr && !ownInit->callsSuperInit &&
        !parentInit->params.empty()) {
      throw CompileError{"class '" + className + "' must call 'super(...)' in 'init' because '" +
                             parent + ".init' takes " + std::to_string(parentInit->params.size()) +
                             " argument(s)",
                         ownInit->line, ownInit->col};
    }

    std::vector<StmtPtr> body;
    CallExpr fieldsCall;
    fieldsCall.callee = makeExpr(VariableExpr{classBuilderName(className, "fields")}, line, col);
    body.push_back(makeClassLet("self", makeExpr(std::move(fieldsCall), line, col), line, col));
    CallExpr methodsCall;
    methodsCall.callee = makeExpr(VariableExpr{classBuilderName(className, "methods")}, line, col);
    methodsCall.args.push_back(classSelf(line, col));
    body.push_back(
        makeClassLet("$methods", makeExpr(std::move(methodsCall), line, col), line, col));
    CallExpr setClass;
    setClass.callee = makeExpr(VariableExpr{"$setClass"}, line, col);
    setClass.args.push_back(classSelf(line, col));
    setClass.args.push_back(makeExpr(LiteralExpr{Value(className)}, line, col));
    setClass.args.push_back(makeExpr(VariableExpr{"$methods"}, line, col));
    body.push_back(makeStmt(ExprStmt{makeExpr(std::move(setClass), line, col)}, line, col));

    // A child init that does not call `super` still needs the parent's
    // zero-argument init to run, exactly like an implicit `super()`.
    if (ownInit != nullptr && parentInit != nullptr && !ownInit->callsSuperInit) {
      CallExpr superInit;
      superInit.callee = makeExpr(
          MemberExpr{makeExpr(MemberExpr{classSelf(line, col), "$super$" + parent}, line, col),
                     "init"},
          line, col);
      body.push_back(makeStmt(ExprStmt{makeExpr(std::move(superInit), line, col)}, line, col));
    }

    if (init != nullptr) {
      CallExpr call;
      call.callee = makeExpr(MemberExpr{classSelf(line, col), "init"}, line, col);
      for (const Param& param : init->params) {
        call.args.push_back(makeExpr(VariableExpr{param.name}, line, col));
      }
      body.push_back(makeStmt(ExprStmt{makeExpr(std::move(call), line, col)}, line, col));
    }
    body.push_back(makeClassReturn("self", line, col));

    fn->params = init != nullptr ? init->params : std::vector<Param>{};
    fn->body = makeStmt(BlockStmt{std::move(body)}, line, col);
    fn->classParent = effective.parent;
    fn->classAncestors = effective.ancestors;
    fn->classInterfaces = effective.interfaces;
    fn->classFields = effective.fields;
    fn->classMethods.clear();
    for (const ClassMethodInfo& method : effective.methods) {
      ClassMethodSig sig;
      sig.name = method.name;
      sig.params = method.params;
      sig.returnType = method.returnType;
      sig.isAsync = method.isAsync;
      fn->classMethods.push_back(std::move(sig));
    }
    fn->classInfo = std::make_shared<ClassInfo>(effective);
    expanded.push_back(std::move(child));
  }
  block->stmts = std::move(expanded);
}

std::unordered_map<std::string, ClassInfo> Parser::effectiveClassInfos() const {
  std::unordered_map<std::string, ClassInfo> result;
  for (const std::string& name : declaredClasses_) {
    auto found = effectiveClasses_.find(name);
    if (found != effectiveClasses_.end()) result[name] = found->second;
  }
  return result;
}

StmtPtr Parser::parseClassDecl(std::vector<AnnotationUse> annotations) {
  const Token& keyword = previous();
  DocComment classDoc = takeCurrentDoc();
  if (nestingDepth_ > 0) {
    // Like `struct`, a class is module-level metadata.
    throw CompileError{"'class' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }
  const Token& name = consume(Tok::Ident, "expected a class name");
  rejectEnumNameAsBinding(name);
  if (declaredClasses_.count(name.lexeme) != 0) {
    throw CompileError{"class '" + name.lexeme + "' is already declared", name.line, name.col};
  }
  if (declaredStructs_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as a struct", name.line,
                       name.col};
  }
  if (annotationNames_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as an annotation", name.line,
                       name.col};
  }
  if (declaredInterfaceNames_.count(name.lexeme) != 0) {
    throw CompileError{"'" + name.lexeme + "' is already declared as an interface", name.line,
                       name.col};
  }
  std::string parent;
  if (match(Tok::Extends)) {
    const Token& first = consume(Tok::Ident, "expected a parent class name");
    parent = first.lexeme;
    while (match(Tok::Dot)) {
      const Token& part = consume(Tok::Ident, "expected a class name after '.'");
      parent += ".";
      parent += part.lexeme;
    }
    if (parent == name.lexeme) {
      throw CompileError{"class '" + name.lexeme + "' cannot extend itself", name.line, name.col};
    }
  }

  std::vector<std::string> implementedInterfaces;
  if (match(Tok::Implements)) {
    do {
      const Token& first = consume(Tok::Ident, "expected an interface name");
      std::string interfaceName = first.lexeme;
      // A qualified import binds `alias.Interface` (PHASE 12.2); the parser
      // seeds exactly that key, so the dotted spelling is the lookup name.
      while (match(Tok::Dot)) {
        const Token& part = consume(Tok::Ident, "expected an interface name after '.'");
        interfaceName += ".";
        interfaceName += part.lexeme;
      }
      implementedInterfaces.push_back(std::move(interfaceName));
    } while (match(Tok::Comma));
  }
  consume(Tok::LBrace, "expected '{' to start the class body");

  auto info = std::make_shared<ClassInfo>();
  info->name = name.lexeme;
  info->parent = parent;
  info->interfaces = implementedInterfaces;
  info->line = keyword.line;
  info->col = keyword.col;
  info->doc = classDoc;
  std::unordered_set<std::string> seenFields;
  std::unordered_set<std::string> seenMethods;

  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the class body");
    if (match(Tok::Semicolon)) continue;  // stray separators are harmless
    DocComment memberDoc = takeDoc();
    bool isAsync = match(Tok::Async);
    if (isAsync) consume(Tok::Fn, "expected 'fn' after 'async'");
    if (isAsync || match(Tok::Fn)) {
      const Token& methodName = consume(Tok::Ident, "expected a method name");
      if (methodName.lexeme == "self") {
        error(methodName, "'self' is reserved inside a class");
      }
      if (isAsync && methodName.lexeme == "init") {
        error(methodName, "'init' cannot be async: the constructor calls it without awaiting");
      }
      if (!seenMethods.insert(methodName.lexeme).second) {
        throw CompileError{
            "duplicate method '" + methodName.lexeme + "' in class '" + name.lexeme + "'",
            methodName.line, methodName.col};
      }
      ClassMethodInfo method;
      method.name = methodName.lexeme;
      method.line = methodName.line;
      method.col = methodName.col;
      method.ownerClass = name.lexeme;
      method.isAsync = isAsync;
      method.params = parseParams();
      for (const Param& param : method.params) {
        if (param.name == "self") error(methodName, "'self' is reserved inside a class");
      }
      method.returnType = parseTypeAnnotation(/*allowVoid=*/true);
      {
        FunctionScope function(functionDepth_);
        AsyncScope scope(asyncDepth_, isAsync ? asyncDepth_ + 1 : 0);
        const std::string savedClass = currentClassName_;
        const std::string savedParent = currentClassParent_;
        const bool savedSuperInit = currentSuperInitUsed_;
        currentClassName_ = name.lexeme;
        currentClassParent_ = parent;
        if (method.name == "init") currentSuperInitUsed_ = false;
        if (check(Tok::Arrow)) {
          const Token& arrow = advance();
          const bool isBlock = check(Tok::LBrace);
          method.body = parseFunctionBody(arrow);
          if (isBlock) {
            match(Tok::Semicolon);
          } else {
            consume(Tok::Semicolon, "expected ';' after the method body");
          }
        } else {
          method.body = parseBlock();
          match(Tok::Semicolon);
        }
        if (method.name == "init") method.callsSuperInit = currentSuperInitUsed_;
        currentSuperInitUsed_ = savedSuperInit;
        currentClassName_ = savedClass;
        currentClassParent_ = savedParent;
      }
      method.doc = std::move(memberDoc);
      info->methods.push_back(std::move(method));
      continue;
    }
    const Token& field = consume(Tok::Ident, "expected a field or a method in the class body");
    if (field.lexeme == "self") error(field, "'self' is reserved inside a class");
    if (!seenFields.insert(field.lexeme).second) {
      throw CompileError{
          "duplicate field '" + field.lexeme + "' in class '" + name.lexeme + "'", field.line,
          field.col};
    }
    StructField entry;
    entry.name = field.lexeme;
    entry.line = field.line;
    entry.col = field.col;
    entry.type = parseTypeAnnotation();
    entry.doc = std::move(memberDoc);
    // `x: int = 5;` (PHASE 6.8.1): an optional default, so a field that never
    // changes does not need an `init` line. The parser only records it; the
    // generated field builder writes it into the instance map instead of `nil`.
    if (match(Tok::Eq)) {
      const std::string savedClass = currentClassName_;
      const std::string savedParent = currentClassParent_;
      currentClassName_ = name.lexeme;
      currentClassParent_ = parent;
      entry.initializer = parseExpression();
      currentClassName_ = savedClass;
      currentClassParent_ = savedParent;
    }
    info->fields.push_back(std::move(entry));
    if (!match(Tok::Semicolon) && !check(Tok::RBrace)) {
      error(peek(), "expected ';' or '}' after the class field");
    }
  }
  consume(Tok::RBrace, "expected '}' to close the class body");
  match(Tok::Semicolon);

  // A field and a method cannot share a name: both are keys of the same map, so
  // one would silently overwrite the other.
  for (const ClassMethodInfo& method : info->methods) {
    if (seenFields.count(method.name) != 0) {
      throw CompileError{"'" + method.name + "' is both a field and a method of class '" +
                             name.lexeme + "'",
                         method.line, method.col};
    }
  }
  if (!implementedInterfaces.empty()) {
    PendingImplementation pending;
    pending.className = name.lexeme;
    pending.interfaceNames = implementedInterfaces;
    pending.info = info;
    pending.line = name.line;
    pending.col = name.col;
    pendingImplementations_.push_back(std::move(pending));
  }

  // `init` defines the constructor: its parameters are the ones the caller
  // writes after the class name. A variadic `init` cannot be forwarded (the
  // constructor would pass the collected array as a single argument), so it is
  // rejected rather than silently mis-called.
  const ClassMethodInfo* init = nullptr;
  for (const ClassMethodInfo& method : info->methods) {
    if (method.name == "init") init = &method;
  }
  if (init != nullptr) {
    for (const Param& param : init->params) {
      if (param.variadic) {
        error(keyword, "'init' cannot take a variadic parameter: the constructor forwards its "
                       "arguments one by one");
      }
    }
    // A field with a non-nullable annotation and no default must be assigned by
    // `init`: the instance starts with `nil` there, so forgetting one leaves a
    // `nil` inside a slot the annotation says is never nil (PHASE 6.8.1). The
    // scan is syntactic — it accepts an assignment anywhere in `init`, including
    // one under a branch that may not run — so it catches the forgotten field,
    // not every path. A class without `init` is left alone: its fields start
    // `nil` by design (documented), and `init` is what opts into the contract.
    SelfWrites writes = collectSelfWrites(*init->body);
    for (const StructField& field : info->fields) {
      if (!field.type.isPresent() || field.type.nullable || field.type.isUnion()) continue;
      if (field.initializer) continue;
      if (writes.initialized.count(field.name) != 0) continue;
      const std::string tail = "'" + field.name + ": " + field.type.name +
                               " = ...') or assign 'self." + field.name + "' in 'init'";
      if (writes.readFirst.count(field.name) != 0) {
        throw CompileError{"field '" + field.name + "' of class '" + name.lexeme +
                               "' is declared '" + field.type.name +
                               "' but 'init' only updates it in place, and a compound "
                               "assignment reads the field first, so it is still nil; give it a "
                               "default (" + tail,
                           field.line, field.col};
      }
      throw CompileError{"field '" + field.name + "' of class '" + name.lexeme +
                             "' is declared '" + field.type.name +
                             "' but 'init' never assigns it; give it a default (" + tail,
                         field.line, field.col};
    }
  }

  // The constructor body and the helper functions are filled in by
  // `expandClassDeclarations` once the whole module is parsed. Deferring the
  // expansion is what lets a class extend one declared later in the file.

  FnDeclStmt constructor;
  constructor.name = name.lexeme;
  constructor.body = makeStmt(BlockStmt{}, keyword.line, keyword.col);
  constructor.isClassConstructor = true;
  constructor.classInfo = info;
  constructor.classParent = parent;
  constructor.classInterfaces = implementedInterfaces;
  constructor.classFields = info->fields;
  for (const ClassMethodInfo& method : info->methods) {
    ClassMethodSig sig;
    sig.name = method.name;
    sig.params = method.params;
    sig.returnType = method.returnType;
    sig.isAsync = method.isAsync;
    constructor.classMethods.push_back(std::move(sig));
  }
  constructor.annotations = std::move(annotations);
  constructor.doc = std::move(classDoc);

  classInfos_[name.lexeme] = info;

  classNames_.insert(name.lexeme);
  declaredClasses_.insert(name.lexeme);
  return makeStmt(std::move(constructor), keyword.line, keyword.col);
}

// Answers whether a lambda head starts here, without consuming it: the caller
// parses it again for real, so this probe only looks and restores the cursor.
bool Parser::atLambda(std::size_t offset) {
  if (peek(offset).type != Tok::Ident && peek(offset).type != Tok::LParen) return false;
  // Parse the head with the real grammar instead of scanning for a narrow
  // spelling of the parameter list: a type annotation accepts a union
  // (`x: int | string`), a callback signature (`f: fn(int): int`) and a
  // generic (`b: Box<int>`), and a hand-written scanner that knew only
  // `: Ident [?]` read every one of those lambdas as a parenthesized
  // expression. The stream is restored either way; the caller parses it again
  // for real, so this probe only answers a question and leaves no state.
  const size_t start = pos_;
  pos_ = start + offset;
  bool isLambda = false;
  bool malformed = false;
  try {
    if (check(Tok::Ident)) {
      // A single parameter needs no parentheses, and it may carry a type:
      // `x => ...`, `x: int => ...` and `rest... => ...` are all lambdas.
      advance();
      parseTypeAnnotation();
      match(Tok::Ellipsis);
    } else {
      parseParams();
    }
    isLambda = check(Tok::Arrow);
  } catch (const CompileError&) {
    malformed = true;
  }
  pos_ = start;
  // A head that does not parse can still be a lambda with a bad annotation
  // (`(x: Nope) => x`). Answer yes so the real parse reports that annotation's
  // error, rather than the caller reading the head as an expression and
  // reporting a stray `:`.
  return isLambda || (malformed && arrowAfterHead(start + offset));
}

bool Parser::arrowAfterHead(std::size_t index) const {
  // `index` is absolute: this scans `tokens_`, not `pos_ + offset`, because the
  // caller has already moved the cursor and the answer is about the stream.
  int depth = 0;
  for (; index < tokens_.size(); ++index) {
    switch (tokens_[index].type) {
      case Tok::LParen:
      case Tok::LBracket:
      case Tok::LBrace:
        ++depth;
        break;
      case Tok::RParen:
      case Tok::RBracket:
      case Tok::RBrace:
        if (depth == 0) return false;
        --depth;
        break;
      case Tok::Arrow:
        if (depth == 0) return true;
        break;
      case Tok::Semicolon:
      case Tok::Comma:
      case Tok::Eq:
      case Tok::Eof:
        if (depth == 0) return false;
        break;
      default:
        break;
    }
  }
  return false;
}

ExprPtr Parser::parseLambda(bool isAsync) {
  const Token& first = peek();
  if (isAsync) consume(Tok::Async, "expected 'async' before the lambda");
  std::vector<Param> params;
  if (check(Tok::Ident)) {
    Param param;
    param.name = advance().lexeme;
    param.type = parseTypeAnnotation();
    params.push_back(std::move(param));
  } else {
    params = parseParams();
  }
  const Token& arrow = consume(Tok::Arrow, "expected '=>' after the lambda parameters");
  StmtPtr body;
  {
    // A lambda is a function boundary: `await` cannot cross it unless the
    // lambda itself is declared `async`, even when it is written inside an
    // async function body.
    FunctionScope function(functionDepth_);
    AsyncScope scope(asyncDepth_, isAsync ? asyncDepth_ + 1 : 0);
    body = parseFunctionBody(arrow);
  }
  LambdaExpr lambda;
  lambda.params = std::move(params);
  lambda.body = std::move(body);
  lambda.isAsync = isAsync;
  return makeExpr(std::move(lambda), first.line, first.col);
}

std::vector<Param> Parser::parseParams(bool allowBareEllipsis, bool* outCVariadic) {
  consume(Tok::LParen, "expected '(' to start the parameter list");
  std::vector<Param> params;
  if (outCVariadic != nullptr) *outCVariadic = false;
  if (!check(Tok::RParen)) {
    while (true) {
      if (check(Tok::RParen)) break;
      // A bare `...` is the C variadic tail of an `extern "C"` declaration
      // (`fn printf(fmt: cstring, ...): int`). It is only accepted where the
      // caller allows it, and it must be last. A Oskel `rest...` names the
      // collected array, so the two spellings never collide.
      if (allowBareEllipsis && check(Tok::Ellipsis)) {
        advance();
        if (outCVariadic != nullptr) *outCVariadic = true;
        match(Tok::Comma);
        if (!check(Tok::RParen)) {
          error(peek(), "'...' must be the last parameter of an 'extern' declaration");
        }
        break;
      }
      const Token& param = consume(Tok::Ident, "expected a parameter name");
      rejectEnumNameAsBinding(param);
      Param parsed;
      parsed.name = param.lexeme;
      // `rest...` collects the extra arguments into an array. The `...` comes
      // after the optional type annotation (`rest...` or `parts: string...`)
      // and must be the last parameter, so anything after it is rejected.
      if (match(Tok::Ellipsis)) {
        parsed.variadic = true;
      } else {
        parsed.type = parseTypeAnnotation();
        if (match(Tok::Ellipsis)) parsed.variadic = true;
      }
      params.push_back(std::move(parsed));
      if (parsed.variadic) {
        // A trailing comma is allowed after the last parameter (including the
        // variadic one), so `fn f(a, rest...,)` parses. Anything else after the
        // variadic is still an error: it must be the last parameter.
        match(Tok::Comma);
        if (!check(Tok::RParen)) {
          error(peek(), "a variadic parameter must be the last one");
        }
        break;
      }
      if (!match(Tok::Comma)) break;
    }
  }
  consume(Tok::RParen, "expected ')' after the parameter list");
  return params;
}

StmtPtr Parser::parseIf() {
  const Token& keyword = previous();
  consume(Tok::LParen, "expected '(' after 'if'");
  auto condition = parseExpression();
  consume(Tok::RParen, "expected ')' after the condition");
  auto thenBranch = parseBody();
  StmtPtr elseBranch;
  if (match(Tok::Else)) {
    if (match(Tok::If)) {
      elseBranch = parseIf();
    } else {
      elseBranch = parseBody();
    }
  }
  match(Tok::Semicolon);
  return makeStmt(IfStmt{std::move(condition), std::move(thenBranch), std::move(elseBranch)},
                  keyword.line, keyword.col);
}

StmtPtr Parser::parseWhile() {
  const Token& keyword = previous();
  consume(Tok::LParen, "expected '(' after 'while'");
  auto condition = parseExpression();
  consume(Tok::RParen, "expected ')' after the condition");
  auto body = parseBody();
  match(Tok::Semicolon);
  return makeStmt(WhileStmt{std::move(condition), std::move(body), ""}, keyword.line, keyword.col);
}

// `do { ... } while (cond);` (PHASE 6.5): a post-test loop. The body runs
// before the condition is tested, so it always runs at least once. The `while`
// and the condition are required; the trailing `;` is optional.
StmtPtr Parser::parseDoWhile() {
  const Token& keyword = previous();
  auto body = parseBlock();
  consume(Tok::While, "expected 'while' after the 'do' body");
  consume(Tok::LParen, "expected '(' after 'while'");
  auto condition = parseExpression();
  consume(Tok::RParen, "expected ')' after the condition");
  match(Tok::Semicolon);
  return makeStmt(DoWhileStmt{std::move(body), std::move(condition), ""}, keyword.line,
                  keyword.col);
}

StmtPtr Parser::parseFor() {
  const Token& keyword = previous();

  // `for-in` accepts an optional pair of parentheses around the loop variable
  // and the iterable: `for x in xs` and `for (x in xs)` are the same. The
  // parenthesized form is told apart from a classic `for` by the lookahead
  // `( IDENT in` (or `( IDENT , IDENT in` for the key/value form), which a
  // classic header (`( init; cond; step )`) never starts with: an initializer
  // is a declaration, an assignment or an expression, none of which is a bare
  // identifier followed by `in`.
  const bool parenthesizedForIn =
      check(Tok::LParen) && peek(1).type == Tok::Ident &&
      (peek(2).type == Tok::In ||
       (peek(2).type == Tok::Comma && peek(3).type == Tok::Ident && peek(4).type == Tok::In));

  if (parenthesizedForIn || !check(Tok::LParen)) {
    if (parenthesizedForIn) consume(Tok::LParen, "expected '(' after 'for'");
    const Token& var = consume(Tok::Ident, "expected a loop variable or '(' after 'for'");
    rejectEnumNameAsBinding(var);
    // `for k, v in map`: an optional second identifier binds the value of each
    // pair, so the loop walks a map as key/value entries. Only meaningful for
    // maps; the compiler reports a clear error for the other iterables.
    std::string valueVar;
    if (match(Tok::Comma)) {
      const Token& valueName = consume(Tok::Ident, "expected a second loop variable after ','");
      rejectEnumNameAsBinding(valueName);
      valueVar = valueName.lexeme;
    }
    consume(Tok::In, "expected 'in' in the for-in loop");
    auto iterable = parseExpression();
    if (parenthesizedForIn) consume(Tok::RParen, "expected ')' after the for-in iterable");
    auto body = parseBody();
    match(Tok::Semicolon);
    return makeStmt(
        ForInStmt{var.lexeme, std::move(valueVar), std::move(iterable), std::move(body), ""},
        keyword.line, keyword.col);
  }

  consume(Tok::LParen, "expected '(' after 'for'");
  StmtPtr init;
  if (match(Tok::Var) || match(Tok::Let) || match(Tok::Const)) {
    init = parseVarDecl();  // consumes the ';'
  } else if (match(Tok::Semicolon)) {
    init = nullptr;
  } else {
    const Token& start = peek();
    auto expr = parseExpression();
    consume(Tok::Semicolon, "expected ';' after the for-loop initializer");
    init = makeStmt(ExprStmt{std::move(expr)}, start.line, start.col);
  }

  ExprPtr condition;
  if (!check(Tok::Semicolon)) condition = parseExpression();
  consume(Tok::Semicolon, "expected ';' after the for-loop condition");

  ExprPtr step;
  if (!check(Tok::RParen)) step = parseExpression();
  consume(Tok::RParen, "expected ')' after the for-loop clauses");

  auto body = parseBody();
  match(Tok::Semicolon);
  return makeStmt(
      ForStmt{std::move(init), std::move(condition), std::move(step), std::move(body), ""},
      keyword.line, keyword.col);
}

StmtPtr Parser::parseReturn() {
  const Token& keyword = previous();
  ExprPtr value;
  if (!check(Tok::Semicolon)) {
    value = parseExpression();
  }
  consume(Tok::Semicolon, "expected ';' after 'return'");
  return makeStmt(ReturnStmt{std::move(value)}, keyword.line, keyword.col);
}

// `defer <block>`. The body must be a `{ ... }` block: a bare expression would
// be evaluated where it appears instead of at scope exit, which is not what
// `defer` means. A trailing `;` after the block is accepted, like other
// statement-position blocks.
StmtPtr Parser::parseDefer() {
  const Token& keyword = previous();
  if (!check(Tok::LBrace)) {
    error(peek(), "expected '{' after 'defer'");
  }
  StmtPtr body = parseBlock();
  match(Tok::Semicolon);
  return makeStmt(DeferStmt{std::move(body)}, keyword.line, keyword.col);
}

StmtPtr Parser::parseBody() {
  if (check(Tok::LBrace)) return parseBlock();
  // Brace-less body: exactly one statement. Wrapping it in a block keeps the
  // AST, the compiler and the bytecode identical to the brace form, so the
  // single statement is a scope of its own (a `let` declared in it does not
  // leak) and a `defer` in it runs when the body exits.
  const Token& start = peek();
  auto statement = parseStatement();
  std::vector<StmtPtr> statements;
  statements.push_back(std::move(statement));
  return makeStmt(BlockStmt{std::move(statements)}, start.line, start.col);
}

StmtPtr Parser::parseBlock() {
  DepthGuard guard(*this);
  // A block is never the program's top level, even when it is a function body
  // parsed while the program flag is set: a `const` declared here is local, so
  // its initializer must be folded now (and a non-constant one is rejected
  // here, not left for `resolveTopLevelConsts`, which never sees it).
  TopLevelScope nested(atTopLevel_, false);
  const Token& open = consume(Tok::LBrace, "expected '{'");
  ++nestingDepth_;
  std::vector<StmtPtr> statements;
  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the block");
    if (match(Tok::Semicolon)) continue;
    statements.push_back(parseStatement());
  }
  --nestingDepth_;
  consume(Tok::RBrace, "expected '}' to close the block");
  return makeStmt(BlockStmt{std::move(statements)}, open.line, open.col);
}

// Parses a Java-style import declaration. The grammar is:
//
//   import <dotted.path>;                 // qualified access
//   import <dotted.path>.*;               // wildcard: names enter the scope
//   import <dotted.path> as <alias>;      // qualified access under `alias`
//   import { a, b } from <dotted.path>;   // selective: only those names
//
// `import` is a top-level declaration: a nested import (inside a block or a
// function body) is a compile error, since the imported names must be visible
// to the whole module.
StmtPtr Parser::parseImport() {
  const Token& keyword = previous();
  if (nestingDepth_ > 0) {
    // Thrown directly, not through `error`, so the message matches the other
    // "only allowed here" diagnostics without the trailing ", found ...".
    throw CompileError{"'import' is only allowed at the top level of a module", keyword.line,
                       keyword.col};
  }

  ImportStmt stmt;
  stmt.doc = takeCurrentDoc();

  if (match(Tok::LBrace)) {
    // Selective: `import { sqrt, pow } from std.math;`
    stmt.mode = ImportStmt::Mode::Selective;
    if (!check(Tok::RBrace)) {
      while (true) {
        if (check(Tok::RBrace)) break;
        const Token& name = consume(Tok::Ident, "expected an imported name");
        // `from` is the contextual keyword that follows the list, not a name
        // the import may introduce: allowing it would make the declaration
        // ambiguous with a user binding named `from`.
        if (name.lexeme == "from") {
          error(name, "'from' cannot be used as an imported name");
        }
        // An imported enum is a name the import introduces, not a binding that
        // shadows one; a local enum of the same name still wins and is rejected.
        if (importedEnumNames_.count(name.lexeme) == 0) rejectEnumNameAsBinding(name);
        stmt.names.push_back(name.lexeme);
        if (!match(Tok::Comma)) break;
      }
    }
    consume(Tok::RBrace, "expected '}' to close the import list");
    if (!check(Tok::Ident) || peek().lexeme != "from") {
      error(peek(), "expected 'from' after the imported names");
    }
    advance();
    // A module path that starts with `from` is the same identifier as the
    // keyword that just preceded it, so `import { x } from from;` is
    // ambiguous. Reject it instead of guessing which `from` is the module.
    if (check(Tok::Ident) && peek().lexeme == "from") {
      error(peek(), "'from' is a keyword and cannot name a module in a selective import");
    }
    stmt.module = parseImportPath();
    consume(Tok::Semicolon, "expected ';' after the import declaration");
    return makeStmt(std::move(stmt), keyword.line, keyword.col);
  }

  stmt.module = parseImportPath();

  if (match(Tok::Dot)) {
    // Wildcard: the only valid continuation after the dot is `*`.
    consume(Tok::Star, "expected '*' after '.' in a wildcard import");
    stmt.mode = ImportStmt::Mode::Wildcard;
  } else if (check(Tok::Ident) && peek().lexeme == "as") {
    advance();
    stmt.mode = ImportStmt::Mode::Qualified;
    const Token& alias = consume(Tok::Ident, "expected an alias name after 'as'");
    rejectEnumNameAsBinding(alias);
    stmt.alias = alias.lexeme;
  } else {
    stmt.mode = ImportStmt::Mode::Qualified;
  }

  consume(Tok::Semicolon, "expected ';' after the import declaration");
  return makeStmt(std::move(stmt), keyword.line, keyword.col);
}

std::string Parser::parseImportPath() {
  // `from` is the separator of the selective form, so a module literally named
  // `from` would make `import { x } from from;` unreadable. Reject it here, at
  // the one place a module path is read, so every import form agrees.
  if (check(Tok::Ident) && peek().lexeme == "from") {
    throw CompileError{
        "'from' is a keyword and cannot name a module; rename the module or "
        "import it under another name",
        peek().line, peek().col};
  }
  const Token& first = consume(Tok::Ident, "expected a module name");
  std::string path = first.lexeme;
  while (check(Tok::Dot)) {
    // A dot only continues the path when an identifier follows; otherwise the
    // dot belongs to the caller (the wildcard `.*` case).
    if (!peek(1).is(Tok::Ident)) break;
    advance();  // '.'
    // `m.from` is as ambiguous as a bare `from`, and it silently became a
    // module named "m.from" before.
    if (peek().lexeme == "from") {
      throw CompileError{"'from' is a keyword and cannot be a module path segment", peek().line,
                         peek().col};
    }
    path += '.';
    path += advance().lexeme;
  }
  return path;
}

// Parses a `switch` statement:
//
//   switch (subject) {
//     case 1: { ... }
//     case 2: case 3: { ... }
//     case 10..=20: { ... }
//     default: { ... }
//   }
//
// A case label is a literal (nil, bool, number, string) or an integer range.
// There is no fallthrough: the body is a block and only the matching case runs.
StmtPtr Parser::parseSwitch() {
  const Token& keyword = previous();
  consume(Tok::LParen, "expected '(' after 'switch'");
  auto subject = parseExpression();
  consume(Tok::RParen, "expected ')' after the switch subject");
  consume(Tok::LBrace, "expected '{' to start the switch body");

  SwitchStmt stmt;
  stmt.subject = std::move(subject);
  bool seenDefault = false;

  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the switch body");
    // A stray ';' between clauses is harmless, as inside a block. This also
    // keeps a multi-line REPL entry working: the REPL retries a program by
    // appending ';', which can land right after a case body.
    if (match(Tok::Semicolon)) continue;

    if (match(Tok::Default)) {
      if (seenDefault) error(previous(), "duplicate 'default' clause");
      seenDefault = true;
      consume(Tok::Colon, "expected ':' after 'default'");
      stmt.defaultBody = parseBlock();
      match(Tok::Semicolon);
      continue;
    }

    if (!match(Tok::Case)) error(peek(), "expected 'case' or 'default' in the switch body");
    SwitchCase entry;
    // One or more labels may share a body: `case 2: case 3: { ... }`.
    while (true) {
      auto label = parseExpression();
      // A case label is a fixed value: a literal (optionally signed), an
      // integer range, a bare name the compiler resolves to an immutable
      // `const`/`let` binding or a unique enum member, or `Enum.MEMBER`
      // (PHASE 6.9). A call or any other expression is not a fixed value and
      // is rejected here; the compiler rejects a name that is not fixed.
      bool enumMember = false;
      if (const auto* member = std::get_if<MemberExpr>(&label->node)) {
        if (!member->safe) {
          // `Color.RED`, and the qualified `geom.Color.RED`: the object chain
          // names the enum. The compiler resolves the value and rejects a
          // member of the wrong enum.
          std::string objectName;
          if (flattenMemberPath(*member->object, objectName)) {
            enumMember = enumNames_.count(objectName) != 0;
          }
        }
      }
      if (!isCaseLabel(label) && !std::holds_alternative<VariableExpr>(label->node) &&
          !enumMember) {
        throw CompileError{"a 'case' label must be a literal, a range, a 'const' name or an enum member",
                           label->line, label->col};
      }
      entry.values.push_back(std::move(label));
      consume(Tok::Colon, "expected ':' after the case label");
      if (!check(Tok::Case)) break;
      advance();  // another label for the same body
    }
    entry.body = parseBlock();
    match(Tok::Semicolon);
    stmt.cases.push_back(std::move(entry));
  }

  consume(Tok::RBrace, "expected '}' to close the switch body");
  match(Tok::Semicolon);
  return makeStmt(std::move(stmt), keyword.line, keyword.col);
}

namespace {

// The type names a pattern may test. A `match` asks the engine what a value is,
// so only the runtime type vocabulary works; `void`, `any`, `Future` and the
// FFI scalar spellings describe the program, not a value it can observe.
bool isPatternTypeName(const std::string& name) {
  return name == "int" || name == "float" || name == "double" || name == "bool" ||
         name == "string" || name == "error" || name == "array" || name == "map" ||
         name == "function" || name == "range";
}

}  // namespace

ExprPtr Parser::parseMatchHead() {
  consume(Tok::LParen, "expected '(' after 'match'");
  auto subject = parseExpression();
  consume(Tok::RParen, "expected ')' after the match subject");
  consume(Tok::LBrace, "expected '{' to start the match body");
  return subject;
}

void Parser::parseMatchArmHead(MatchArm& arm) {
  if (!match(Tok::Case)) error(peek(), "expected 'case' or 'default' in the match body");
  // `case 1 | 2:` matches either pattern; the arm body runs once.
  while (true) {
    arm.patterns.push_back(parsePattern());
    if (!match(Tok::Pipe)) break;
  }
  if (match(Tok::If)) arm.guard = parseExpression();
  consume(Tok::Colon, "expected ':' after the match pattern");
}

StmtPtr Parser::parseMatch() {
  const Token& keyword = previous();
  MatchStmt stmt;
  stmt.subject = parseMatchHead();
  bool seenDefault = false;

  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the match body");
    if (match(Tok::Semicolon)) continue;

    if (match(Tok::Default)) {
      if (seenDefault) error(previous(), "duplicate 'default' clause");
      seenDefault = true;
      consume(Tok::Colon, "expected ':' after 'default'");
      stmt.defaultBody = parseBlock();
      match(Tok::Semicolon);
      continue;
    }

    MatchArm arm;
    parseMatchArmHead(arm);
    if (!check(Tok::LBrace)) {
      error(peek(),
            "a match statement takes a '{ ... }' block per arm; a match used as a value "
            "(e.g. 'return match (...)') takes an expression");
    }
    arm.body = parseBlock();
    match(Tok::Semicolon);
    stmt.arms.push_back(std::move(arm));
  }
  consume(Tok::RBrace, "expected '}' to close the match body");
  match(Tok::Semicolon);
  return makeStmt(std::move(stmt), keyword.line, keyword.col);
}

bool Parser::looksLikeBlock() const {
  if (!check(Tok::LBrace)) return false;
  int depth = 0;
  for (int k = 0;; ++k) {
    const Token& token = peek(k);
    switch (token.type) {
      case Tok::LParen:
      case Tok::LBracket:
      case Tok::LBrace:
        ++depth;
        continue;
      case Tok::RParen:
      case Tok::RBracket:
      case Tok::RBrace:
        --depth;
        if (depth == 0) return false;  // a map literal (possibly empty)
        continue;
      case Tok::Eof:
        return false;
      default:
        break;
    }
    if (depth != 1) continue;
    if (token.type == Tok::Colon) return false;     // a map entry
    if (token.type == Tok::Semicolon) return true;  // a statement
  }
}

ExprPtr Parser::parseMatchExpr() {
  const Token& keyword = previous();
  MatchExpr expr;
  expr.subject = parseMatchHead();
  bool seenDefault = false;

  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the match body");
    if (match(Tok::Semicolon)) continue;

    if (match(Tok::Default)) {
      if (seenDefault) error(previous(), "duplicate 'default' clause");
      seenDefault = true;
      consume(Tok::Colon, "expected ':' after 'default'");
      if (looksLikeBlock()) {
        error(peek(),
              "a match used as a value takes an expression per arm; write 'default: value', or "
              "use a match statement with '{ ... }' blocks");
      }
      expr.defaultValue = parseExpression();
      match(Tok::Semicolon);
      continue;
    }

    MatchArm arm;
    parseMatchArmHead(arm);
    if (looksLikeBlock()) {
      error(peek(),
            "a match used as a value takes an expression per arm; write 'case PATTERN: value', "
            "or use a match statement with '{ ... }' blocks");
    }
    arm.value = parseExpression();
    match(Tok::Semicolon);
    expr.arms.push_back(std::move(arm));
  }
  consume(Tok::RBrace, "expected '}' to close the match body");
  return makeExpr(std::move(expr), keyword.line, keyword.col);
}

PatternPtr Parser::parsePattern(bool shorthand) {
  const Token& start = peek();
  auto pattern = std::make_shared<Pattern>();
  pattern->line = start.line;
  pattern->col = start.col;

  // `let name`: an explicit binding. `_` on its own is the wildcard.
  if (match(Tok::Let)) {
    const Token& name = consume(Tok::Ident, "expected a name after 'let' in a pattern");
    if (name.lexeme == "_") error(name, "'_' is already the wildcard; drop 'let'");
    pattern->node = BindingPattern{name.lexeme};
    return pattern;
  }
  if (check(Tok::Ident) && peek().lexeme == "_") {
    advance();
    pattern->node = WildcardPattern{};
    return pattern;
  }

  // `error(e)` binds the error value; `error` alone is a type pattern below.
  if (check(Tok::Ident) && peek().lexeme == "error" && peek(1).type == Tok::LParen) {
    advance();  // error
    advance();  // (
    ErrorPattern errorPattern;
    if (check(Tok::Ident)) {
      const Token& binding = advance();
      if (binding.lexeme == "_") error(binding, "'_' is already the wildcard; drop the binding");
      errorPattern.binding = binding.lexeme;
    }
    consume(Tok::RParen, "expected ')' to close the 'error' pattern");
    pattern->node = std::move(errorPattern);
    return pattern;
  }

  // `Point { x, y }` destructures a struct or a class by field.
  if (check(Tok::Ident) && peek(1).type == Tok::LBrace) {
    const Token& name = advance();
    return parseStructPattern(name);
  }

  if (check(Tok::LBracket)) {
    advance();
    return parseArrayPattern();
  }

  if (check(Tok::Ident)) {
    const std::string name = peek().lexeme;
    const bool followedByDot = peek(1).type == Tok::Dot || peek(1).type == Tok::QuestionDot;
    if (!followedByDot) {
      if (isPatternTypeName(name)) {
        advance();
        pattern->node = TypePattern{name};
        return pattern;
      }
      if (classNames_.count(name) != 0) {
        advance();
        pattern->node = TypePattern{name};
        return pattern;
      }
      if (structNames_.count(name) != 0) {
        error(peek(),
              "a struct is erased at run time; write '" + name + " { ... }' to destructure it");
      }
      if (isKnownTypeName(name)) {
        error(peek(), "'" + name + "' is not a runtime type; a pattern tests 'int', 'float', " +
                          "'double', 'bool', 'string', 'error', 'array', 'map', 'function', " +
                          "'range' or a class name");
      }
      // Inside a destructuring pattern a bare name binds the value; at the top
      // of an arm it names a constant (or an enum member), because `let name`
      // is the explicit binding spelling there.
      if (shorthand) {
        advance();
        pattern->node = BindingPattern{name};
        return pattern;
      }
    }
  }

  ExprPtr value = parsePatternValue();
  if (check(Tok::DotDot) || check(Tok::DotDotEq)) {
    RangePattern range;
    range.inclusive = advance().type == Tok::DotDotEq;
    range.begin = std::move(value);
    range.end = parsePatternValue();
    pattern->node = std::move(range);
    return pattern;
  }
  pattern->node = LiteralPattern{std::move(value)};
  return pattern;
}

PatternPtr Parser::parseStructPattern(const Token& name) {
  consume(Tok::LBrace, "expected '{' to start the struct pattern");
  StructPattern pattern;
  pattern.typeName = name.lexeme;
  while (!check(Tok::RBrace)) {
    if (check(Tok::Eof)) error(peek(), "expected '}' to close the struct pattern");
    const Token& field = consume(Tok::Ident, "expected a field name in the struct pattern");
    if (match(Tok::Colon)) {
      // A sub-pattern is a destructuring position too, so a bare name there
      // binds (`Point { x: left }`); a type name and a `Color.RED` path keep
      // their meaning.
      pattern.fields.emplace_back(field.lexeme, parsePattern(true));
    } else {
      auto binding = std::make_shared<Pattern>();
      binding->line = field.line;
      binding->col = field.col;
      binding->node = BindingPattern{field.lexeme};
      pattern.fields.emplace_back(field.lexeme, std::move(binding));
    }
    if (!match(Tok::Comma)) break;
  }
  consume(Tok::RBrace, "expected '}' to close the struct pattern");
  auto result = std::make_shared<Pattern>();
  result->line = name.line;
  result->col = name.col;
  result->node = std::move(pattern);
  return result;
}

PatternPtr Parser::parseArrayPattern() {
  const Token& open = previous();  // '['
  ArrayPattern pattern;
  while (!check(Tok::RBracket)) {
    if (check(Tok::Eof)) error(peek(), "expected ']' to close the array pattern");
    if (match(Tok::Ellipsis)) {
      const Token& rest = consume(Tok::Ident, "expected a name after '...' in an array pattern");
      auto binding = std::make_shared<Pattern>();
      binding->line = rest.line;
      binding->col = rest.col;
      if (rest.lexeme == "_") {
        binding->node = WildcardPattern{};
      } else {
        binding->node = BindingPattern{rest.lexeme};
      }
      pattern.rest = std::move(binding);
      match(Tok::Comma);
      if (!check(Tok::RBracket)) {
        error(peek(), "'...' must be the last element of an array pattern");
      }
      break;
    }
    pattern.elements.push_back(parsePattern(true));
    if (!match(Tok::Comma)) break;
  }
  consume(Tok::RBracket, "expected ']' to close the array pattern");
  auto result = std::make_shared<Pattern>();
  result->line = open.line;
  result->col = open.col;
  result->node = std::move(pattern);
  return result;
}

ExprPtr Parser::parsePatternValue() {
  ExprPtr value;
  if (check(Tok::Minus) || check(Tok::Plus)) {
    const Token& op = advance();
    if (!check(Tok::Int) && !check(Tok::Double) && !check(Tok::Float)) {
      error(peek(), "expected a number after '" + op.lexeme + "' in a pattern");
    }
    value = makeExpr(UnaryExpr{op.type, parsePrimary()}, op.line, op.col);
  } else if (check(Tok::Int) || check(Tok::Double) || check(Tok::Float) || check(Tok::Str) ||
             check(Tok::True) || check(Tok::False) || check(Tok::Nil) || check(Tok::Ident)) {
    value = parsePrimary();
  } else {
    error(peek(),
          "expected a pattern: a literal, a range, a type name, 'error(...)', a "
          "destructuring pattern, 'let name' or '_'");
  }
  // A constant path (`Color.RED`, `geom.Color.RED`); a call or an index is not a
  // fixed value and is rejected when the pattern is compiled.
  while (check(Tok::Dot) || check(Tok::QuestionDot)) {
    const Token& dot = advance();
    const Token& member = consume(Tok::Ident, "expected a member name after '.'");
    value = makeExpr(MemberExpr{std::move(value), member.lexeme, dot.type == Tok::QuestionDot},
                     dot.line, dot.col);
  }
  return value;
}

StmtPtr Parser::parseExpressionStatement() {
  const Token& start = peek();
  auto expr = parseExpression();
  consume(Tok::Semicolon, "expected ';' after expression");
  return makeStmt(ExprStmt{std::move(expr)}, start.line, start.col);
}

// --------------------------------------------------------------- expressions

ExprPtr Parser::parseExpression() { return parseAssignment(); }

ExprPtr Parser::parseAssignment() {
  DepthGuard guard(*this);
  auto target = parseTernary();
  if (isAssignOp(peek().type)) {
    const Token& op = advance();
    if (!isAssignable(target)) error(op, "invalid assignment target");
    auto value = parseAssignment();
    return makeExpr(AssignExpr{std::move(target), op.type, std::move(value), op.line, op.col},
                    op.line, op.col);
  }
  return target;
}

ExprPtr Parser::parseTernary() {
  const Token& start = peek();
  auto condition = parseCatch();
  if (match(Tok::Question)) {
    auto thenExpr = parseAssignment();
    consume(Tok::Colon, "expected ':' in ternary expression");
    auto elseExpr = parseAssignment();
    return makeExpr(TernaryExpr{std::move(condition), std::move(thenExpr), std::move(elseExpr)},
                    start.line, start.col);
  }
  return condition;
}

// `expr catch default` (PHASE 6.7.3). Binds looser than `??` so
// `a ?? b catch c` recovers from the result of the coalescing, and
// left-associatively so `a() catch b() catch c` recovers at the first
// failure. The fallback is a full `??`-level expression, so a chained
// `catch` groups to the left.
ExprPtr Parser::parseCatch() {
  auto lhs = parseNullCoalesce();
  while (match(Tok::Catch)) {
    const Token& op = previous();
    auto rhs = parseNullCoalesce();
    lhs = makeExpr(CatchExpr{std::move(lhs), std::move(rhs)}, op.line, op.col);
  }
  return lhs;
}

// `??` (null coalescing, PHASE 6.5). Binds looser than `||` so `a || b ?? c`
// groups as `(a || b) ?? c`, and left-associatively so `a ?? b ?? c` is
// `(a ?? b) ?? c`. It is compiled as a short-circuiting binary, exactly like
// `&&`/`||`, so the right-hand side is evaluated only when the left is nil.
ExprPtr Parser::parseNullCoalesce() {
  auto lhs = parseOr();
  while (match(Tok::QuestionQuestion)) {
    const Token& op = previous();
    auto rhs = parseOr();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseOr() {
  auto lhs = parseAnd();
  while (match(Tok::PipePipe)) {
    const Token& op = previous();
    auto rhs = parseAnd();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseAnd() {
  auto lhs = parseBitOr();
  while (match(Tok::AmpAmp)) {
    const Token& op = previous();
    auto rhs = parseBitOr();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseBitOr() {
  auto lhs = parseBitXor();
  while (match(Tok::Pipe)) {
    const Token& op = previous();
    auto rhs = parseBitXor();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseBitXor() {
  auto lhs = parseBitAnd();
  while (match(Tok::Caret)) {
    const Token& op = previous();
    auto rhs = parseBitAnd();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseBitAnd() {
  auto lhs = parseEquality();
  while (match(Tok::Amp)) {
    const Token& op = previous();
    auto rhs = parseEquality();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseEquality() {
  auto lhs = parseComparison();
  while (check(Tok::EqEq) || check(Tok::BangEq)) {
    const Token& op = advance();
    auto rhs = parseComparison();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseComparison() {
  auto lhs = parseShift();
  while (check(Tok::Lt) || check(Tok::LtEq) || check(Tok::Gt) || check(Tok::GtEq) ||
         check(Tok::In)) {
    const Token& op = advance();
    auto rhs = parseShift();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseShift() {
  auto lhs = parseRange();
  while (check(Tok::Shl) || check(Tok::Shr)) {
    const Token& op = advance();
    auto rhs = parseRange();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseRange() {
  const Token& start = peek();
  auto lhs = parseAdditive();
  if (check(Tok::DotDot) || check(Tok::DotDotEq)) {
    const Token& op = advance();
    auto rhs = parseAdditive();
    if (check(Tok::DotDot) || check(Tok::DotDotEq)) {
      error(peek(), "range bounds cannot be ranges (use a variable for a chained range)");
    }
    return makeExpr(RangeExpr{std::move(lhs), std::move(rhs), op.type == Tok::DotDotEq}, start.line,
                    start.col);
  }
  return lhs;
}

ExprPtr Parser::parseAdditive() {
  auto lhs = parseMultiplicative();
  while (check(Tok::Plus) || check(Tok::Minus)) {
    const Token& op = advance();
    auto rhs = parseMultiplicative();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parseMultiplicative() {
  auto lhs = parseUnary();
  while (check(Tok::Star) || check(Tok::Slash) || check(Tok::Percent)) {
    const Token& op = advance();
    auto rhs = parseUnary();
    lhs = makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                   op.col);
  }
  return lhs;
}

ExprPtr Parser::parsePower() {
  auto lhs = parsePostfix();
  if (match(Tok::StarStar)) {
    const Token& op = previous();
    auto rhs = parseUnary();
    return makeExpr(BinaryExpr{std::move(lhs), op.type, std::move(rhs), op.line, op.col}, op.line,
                    op.col);
  }
  return lhs;
}

ExprPtr Parser::parseUnary() {
  DepthGuard guard(*this);
  // `++x` / `--x`: prefix update. It binds like the other prefix operators,
  // so `++a.b` updates the member and `++a[i]` updates the element.
  if (check(Tok::PlusPlus) || check(Tok::MinusMinus)) {
    const Token& op = advance();
    auto operand = parseUnary();
    if (!isAssignable(operand)) error(op, "invalid increment/decrement target");
    return makeExpr(AssignExpr{std::move(operand), op.type, nullptr, op.line, op.col}, op.line,
                    op.col);
  }
  // `await expr` (PHASE 11.1): unwrap a `Future`. It binds like the other
  // prefix operators, so `await f().x` awaits the call and then reads `.x`.
  // It is allowed inside an `async fn` and at the program/module top level
  // (PHASE 11.2.4a); any other function body rejects it.
  if (check(Tok::Await)) {
    const Token& op = advance();
    if (asyncDepth_ == 0 && functionDepth_ > 0) {
      throw CompileError{"'await' is only allowed inside an 'async fn' or at the top level",
                         op.line, op.col};
    }
    auto operand = parseUnary();
    return makeExpr(AwaitExpr{std::move(operand)}, op.line, op.col);
  }
  // `spawn expr` (PHASE 11.2.2): start an async call as a task. It binds like
  // `await`, so `spawn f()` spawns the call, not a member of its result.
  if (check(Tok::Spawn)) {
    const Token& op = advance();
    if (asyncDepth_ == 0) {
      throw CompileError{"'spawn' is only allowed inside an 'async fn'", op.line, op.col};
    }
    auto operand = parseUnary();
    return makeExpr(SpawnExpr{std::move(operand)}, op.line, op.col);
  }
  // `yield()` (PHASE 11.2.2): hand control to the ready queue. The empty
  // parentheses are optional in statement position, so `yield;` is accepted.
  if (check(Tok::Yield)) {
    const Token& op = advance();
    if (asyncDepth_ == 0) {
      throw CompileError{"'yield' is only allowed inside an 'async fn'", op.line, op.col};
    }
    if (match(Tok::LParen)) consume(Tok::RParen, "expected ')' after 'yield('");
    return makeExpr(YieldExpr{}, op.line, op.col);
  }
  // `try expr` (PHASE 6.7.3): prefix propagation. It binds like the other
  // prefix operators (`-`, `!`, `~`), so it applies to the whole postfix
  // operand: `try f().x` propagates the result of the member access.
  if (check(Tok::Try)) {
    const Token& op = advance();
    auto operand = parseUnary();
    return makeExpr(TryExpr{std::move(operand)}, op.line, op.col);
  }
  if (check(Tok::Bang) || check(Tok::Minus) || check(Tok::Plus) || check(Tok::Tilde)) {
    const Token& op = advance();
    // `-9223372036854775808` is the smallest `int`, but its magnitude (2^63)
    // has no positive 64-bit representation. The lexer flags such a literal,
    // and a unary minus is the one place it is valid: fold the sign into the
    // literal here so no wrapping negation is emitted. `**` and the postfix
    // operators bind tighter than unary minus, so `-2^63 ** 2` is
    // `-(2^63 ** 2)`: there the literal is not directly under the minus and the
    // ordinary range check must fire.
    if (op.type == Tok::Minus && check(Tok::Int) && peek().intNeedsNegation &&
        !bindsTighterThanUnary(peek(1).type)) {
      const Token& number = advance();
      return makeExpr(LiteralExpr{Value(number.intValue)}, op.line, op.col);
    }
    auto operand = parseUnary();
    return makeExpr(UnaryExpr{op.type, std::move(operand), op.line, op.col}, op.line, op.col);
  }
  return parsePower();
}

ExprPtr Parser::parsePostfix() {
  auto expr = parsePrimary();
  while (true) {
    // `f<int>(...)` (PHASE 15): explicit type arguments. The `<` must touch the
    // callee (`f < int` is still a comparison), which keeps the grammar
    // unambiguous without a `::<...>` escape.
    if (auto* variable = std::get_if<VariableExpr>(&expr->node)) {
      if (check(Tok::Lt) && peek().line == expr->line &&
          peek().col == expr->col + static_cast<int>(variable->name.size())) {
        std::vector<TypeRef> typeArgs = parseTypeArgumentList("call to '" + variable->name + "'");
        if (!check(Tok::LParen)) {
          error(peek(), "expected '(' after the type arguments of '" + variable->name + "'");
        }
        const Token& open = advance();
        std::vector<ExprPtr> args;
        if (!check(Tok::RParen)) {
          while (true) {
            if (check(Tok::RParen)) break;
            args.push_back(parseExpression());
            if (!match(Tok::Comma)) break;
          }
        }
        consume(Tok::RParen, "expected ')' after the arguments");
        expr = makeExpr(CallExpr{std::move(expr), std::move(args), std::move(typeArgs)}, open.line,
                        open.col);
        continue;
      }
    }
    if (match(Tok::LParen)) {
      const Token& open = previous();
      std::vector<ExprPtr> args;
      if (!check(Tok::RParen)) {
        while (true) {
          if (check(Tok::RParen)) break;
          args.push_back(parseExpression());
          if (!match(Tok::Comma)) break;
        }
      }
      consume(Tok::RParen, "expected ')' after the arguments");
      expr = makeExpr(CallExpr{std::move(expr), std::move(args)}, open.line, open.col);
    } else if (match(Tok::LBracket)) {
      const Token& open = previous();
      // `obj[start:end:step]` (slicing): a ':' inside the brackets starts a
      // slice. `obj[:end]` has no start, `obj[start:]` has no end, and the
      // `step` after a second ':' may be omitted too (`obj[::2]`).
      ExprPtr first = check(Tok::Colon) ? nullptr : parseExpression();
      if (match(Tok::Colon)) {
        ExprPtr end;
        if (!check(Tok::RBracket) && !check(Tok::Colon)) end = parseExpression();
        ExprPtr step;
        if (match(Tok::Colon) && !check(Tok::RBracket)) step = parseExpression();
        consume(Tok::RBracket, "expected ']' after the slice");
        expr = makeExpr(
            SliceExpr{std::move(expr), std::move(first), std::move(end), std::move(step)},
            open.line, open.col);
      } else {
        consume(Tok::RBracket, "expected ']' after the index");
        expr = makeExpr(IndexExpr{std::move(expr), std::move(first)}, open.line, open.col);
      }
    } else if (match(Tok::Dot)) {
      const Token& dot = previous();
      // `catch` is a keyword, but it is also a Future method name; after a dot
      // the token is unambiguous, so accept it as a member name.
      const Token& name =
          check(Tok::Catch) ? advance() : consume(Tok::Ident, "expected a member name after '.'");
      expr = makeExpr(MemberExpr{std::move(expr), name.lexeme}, dot.line, dot.col);
    } else if (match(Tok::QuestionDot)) {
      // `a?.b` (PHASE 6.5): safe member access; yields nil when `a` is nil.
      const Token& dot = previous();
      const Token& name =
          check(Tok::Catch) ? advance() : consume(Tok::Ident, "expected a member name after '?.'");
      expr = makeExpr(MemberExpr{std::move(expr), name.lexeme, true}, dot.line, dot.col);
    } else if (match(Tok::BangBang)) {
      // `a!!` (PHASE 6.5): non-null assertion; raises at runtime if `a` is nil.
      const Token& op = previous();
      expr = makeExpr(NonNullExpr{std::move(expr)}, op.line, op.col);
    } else if (check(Tok::PlusPlus) || check(Tok::MinusMinus)) {
      // `x++` / `x--`: postfix update. It yields the value before the update
      // and binds tighter than every operator except the other postfix forms.
      const Token& op = advance();
      if (!isAssignable(expr)) error(op, "invalid increment/decrement target");
      AssignExpr update{std::move(expr), op.type, nullptr, op.line, op.col};
      update.postfix = true;
      expr = makeExpr(std::move(update), op.line, op.col);
    } else {
      break;
    }
  }
  return expr;
}

ExprPtr Parser::parsePrimary() {
  const Token& token = peek();

  // `match` in expression position answers a value: each arm is an expression
  // (`return match (v) { case int: "n"; }`). A `match` that starts a statement
  // is the block form, parsed by `parseStatement`.
  if (match(Tok::Match)) return parseMatchExpr();
  if (match(Tok::Int)) {
    if (token.intNeedsNegation) {
      throw CompileError{
          "integer literal is out of range; at this magnitude only "
          "'-9223372036854775808' fits in an int",
          token.line, token.col};
    }
    return makeExpr(LiteralExpr{Value(token.intValue)}, token.line, token.col);
  }
  if (match(Tok::Double)) {
    return makeExpr(LiteralExpr{Value(token.floatValue)}, token.line, token.col);
  }
  if (match(Tok::Float)) {
    return makeExpr(LiteralExpr{Value::fromFloat(static_cast<float>(token.floatValue))},
                    token.line, token.col);
  }
  if (match(Tok::Str)) return buildString(token);
  if (match(Tok::True)) return makeExpr(LiteralExpr{Value(true)}, token.line, token.col);
  if (match(Tok::False)) return makeExpr(LiteralExpr{Value(false)}, token.line, token.col);
  if (match(Tok::Nil)) return makeExpr(LiteralExpr{Value()}, token.line, token.col);
  if (match(Tok::Super)) {
    if (currentClassParent_.empty()) {
      throw CompileError{"'super' is only valid inside a class that extends another class",
                         token.line, token.col};
    }
    // `super.foo` reads the parent's method table attached to `self`; a bare
    // `super(...)` is the parent's `init`. The table is keyed by the parent's
    // spelling, so a chain with several levels keeps each `super` lexical.
    ExprPtr table = makeExpr(MemberExpr{makeExpr(VariableExpr{"self"}, token.line, token.col),
                                        "$super$" + currentClassParent_},
                             token.line, token.col);
    if (check(Tok::LParen)) {
      currentSuperInitUsed_ = true;
      table = makeExpr(MemberExpr{std::move(table), "init"}, token.line, token.col);
    } else if (check(Tok::Dot) && peek(1).type == Tok::Ident && peek(1).lexeme == "init") {
      currentSuperInitUsed_ = true;
    }
    return table;
  }
  if (check(Tok::Async)) {
    if (!atLambda(1)) error(peek(), "expected a lambda after 'async'");
    return parseLambda(true);
  }
  if (atLambda()) return parseLambda();
  if (match(Tok::Ident)) {
    // An enum name is a namespace, not a value: `Color` alone is meaningless,
    // only `Color.MEMBER` (or a bare member) names an integer.
    if (enumNames_.count(token.lexeme) != 0 && !check(Tok::Dot)) {
      throw CompileError{"enum '" + token.lexeme + "' is not a value; use '" + token.lexeme +
                             ".MEMBER'",
                         token.line, token.col};
    }
    // `Point { x: 1, y: 2 }` (PHASE 6.5), `Box<int> { ... }` (PHASE 15) and a
    // qualified `std.datetime.Date { ... }`: a name that a declaration or an
    // import bound, optionally applied to type arguments, followed by `{`, is a
    // struct literal. Gating on the known name keeps `for x in name { ... }`
    // unambiguous and leaves `p.x` member access: the whole dotted chain must be
    // a struct for the literal form to win.
    {
      std::string structName = token.lexeme;
      // The name is already consumed, so `ahead` counts the tokens after it.
      std::size_t ahead = 0;
      while (peek(ahead).is(Tok::Dot) && peek(ahead + 1).is(Tok::Ident)) {
        structName += ".";
        structName += peek(ahead + 1).lexeme;
        ahead += 2;
      }
      auto generic = genericStructArities_.find(structName);
      const bool instantiation = generic != genericStructArities_.end() && peek(ahead).is(Tok::Lt);
      if (structNames_.count(structName) != 0 && (instantiation || peek(ahead).is(Tok::LBrace))) {
        for (std::size_t k = 0; k < ahead; ++k) advance();
        std::vector<TypeRef> typeArgs;
        // A generic struct name followed by `<` is always an instantiation, so a
        // malformed list is a real error rather than a comparison.
        if (instantiation) {
          typeArgs = parseTypeArgumentList("struct literal '" + structName + "'");
          if (typeArgs.size() != generic->second) {
            throw CompileError{"struct '" + structName + "' expects " +
                                   std::to_string(generic->second) + " type argument" +
                                   (generic->second == 1 ? "" : "s") + ", got " +
                                   std::to_string(typeArgs.size()),
                               token.line, token.col};
          }
          if (!check(Tok::LBrace)) {
            error(peek(), "expected '{' after the struct type arguments");
          }
        }
        return parseStructLiteralBody(structName, std::move(typeArgs), token.line, token.col);
      }
    }
    return makeExpr(VariableExpr{token.lexeme}, token.line, token.col);
  }
  if (match(Tok::LParen)) {
    auto expr = parseExpression();
    consume(Tok::RParen, "expected ')' after the expression");
    return expr;
  }
  if (match(Tok::LBracket)) {
    std::vector<ExprPtr> elements;
    if (!check(Tok::RBracket)) {
      while (true) {
        if (check(Tok::RBracket)) break;
        elements.push_back(parseExpression());
        if (!match(Tok::Comma)) break;
      }
    }
    consume(Tok::RBracket, "expected ']' to close the array literal");
    return makeExpr(ArrayExpr{std::move(elements)}, token.line, token.col);
  }
  if (match(Tok::LBrace)) {
    std::vector<MapEntry> entries;
    if (!check(Tok::RBrace)) {
      while (true) {
        if (check(Tok::RBrace)) break;
        // Key forms: identifier, string literal, numeric/bool/nil literal
        // (stored as literalKey), or `[expr]` for computed keys (keyExpr).
        std::string key;
        ExprPtr keyExpr;
        if (check(Tok::Ident)) {
          key = advance().lexeme;
        } else if (check(Tok::Str)) {
          const Token& keyToken = advance();
          if (keyToken.parts.size() != 1 || keyToken.parts[0].isExpr) {
            error(keyToken, "map keys must be plain strings or identifiers");
          }
          key = keyToken.parts[0].text;
        } else if (check(Tok::Int)) {
          const Token& keyToken = advance();
          if (keyToken.intNeedsNegation) {
            throw CompileError{"integer literal is out of range", keyToken.line, keyToken.col};
          }
          key = std::to_string(keyToken.intValue);
        } else if (check(Tok::Double)) {
          key = Value(advance().floatValue).toString();
        } else if (check(Tok::Float)) {
          key = Value::fromFloat(static_cast<float>(advance().floatValue)).toString();
        } else if (check(Tok::True)) {
          advance();
          key = "true";
        } else if (check(Tok::False)) {
          advance();
          key = "false";
        } else if (check(Tok::Nil)) {
          advance();
          key = "nil";
        } else if (check(Tok::LBracket)) {
          advance();
          keyExpr = parseExpression();
          consume(Tok::RBracket, "expected ']' after the computed map key");
        } else {
          error(peek(), "expected a string, identifier, scalar literal or [expr] map key");
        }
        consume(Tok::Colon, "expected ':' after the map key");
        entries.push_back(MapEntry{std::move(key), std::move(keyExpr), parseExpression()});
        if (!match(Tok::Comma)) break;
      }
    }
    consume(Tok::RBrace, "expected '}' to close the map literal");
    return makeExpr(MapExpr{std::move(entries)}, token.line, token.col);
  }
  if (check(Tok::Fn)) {
    error(peek(),
          "'fn' only declares named functions; write a lambda as 'x => expr' or "
          "'(a, b) => expr'");
  }

  error(token, "expected an expression");
}

// Body of a struct literal, the `{ ... }` after a struct type name (the name
// is already consumed). Field values are full expressions; keys must be
// identifiers (the field names). Duplicate keys are rejected here so the
// compiler can rely on them being unique.
ExprPtr Parser::parseStructLiteralBody(const std::string& typeName, std::vector<TypeRef> typeArgs,
                                       int line, int col) {
  consume(Tok::LBrace, "expected '{' after the struct name");
  std::vector<StructLitEntry> entries;
  std::unordered_set<std::string> seen;
  if (!check(Tok::RBrace)) {
    while (true) {
      if (check(Tok::RBrace)) break;
      const Token& field = consume(Tok::Ident, "expected a field name in the struct literal");
      if (!seen.insert(field.lexeme).second) {
        throw CompileError{"duplicate field '" + field.lexeme + "' in the struct literal",
                           field.line, field.col};
      }
      // Field shorthand: `Point { x, y }` is sugar for `Point { x: x, y: y }`,
      // so the field's value is the variable of the same name in scope. The
      // colon form and the shorthand may mix freely (`Point { x, y: 2 }`).
      if (match(Tok::Colon)) {
        entries.push_back(StructLitEntry{field.lexeme, parseExpression()});
      } else {
        entries.push_back(StructLitEntry{
            field.lexeme, makeExpr(VariableExpr{field.lexeme}, field.line, field.col)});
      }
      if (!match(Tok::Comma)) break;
    }
  }
  consume(Tok::RBrace, "expected '}' to close the struct literal");
  StructLitExpr literal{typeName, std::move(entries)};
  literal.typeArgs = std::move(typeArgs);
  return makeExpr(std::move(literal), line, col);
}

ExprPtr Parser::buildString(const Token& token) {
  if (token.parts.size() == 1 && !token.parts[0].isExpr) {
    return makeExpr(LiteralExpr{Value(token.parts[0].text)}, token.line, token.col);
  }

  InterpExpr node;
  for (const auto& part : token.parts) {
    InterpPart piece;
    piece.line = part.line;
    piece.col = part.col;
    if (part.isExpr) {
      try {
        auto tokens = lex(part.text, part.line, part.col);
        Parser sub(std::move(tokens), where_);
        // Carry the current depth over: a nested interpolation (`"${"${...}"}"`)
        // recurses through a fresh sub-parser per level, so without this the
        // guard would reset to zero at every level and never fire.
        sub.depth_ = depth_;
        piece.content = sub.parseFullExpression();
      } catch (const CompileError& err) {
        throw CompileError{"in string interpolation: " + err.message, err.line, err.col};
      }
    } else {
      piece.content = part.text;
    }
    node.parts.push_back(std::move(piece));
  }
  return makeExpr(std::move(node), token.line, token.col);
}
