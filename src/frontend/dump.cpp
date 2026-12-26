#include "frontend/dump.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "frontend/lexer.h"

namespace {

// A number's bit pattern, so `1.5` and a value that prints the same but differs
// in its last bit are told apart. `float` narrows first: it is a binary32 value
// held in a double, and the pattern printed is the binary32 one.
std::string bitPattern(bool binary32, double value) {
  std::uint64_t bits = 0;
  if (binary32) {
    const float narrowed = static_cast<float>(value);
    std::uint32_t raw = 0;
    std::memcpy(&raw, &narrowed, sizeof raw);
    bits = raw;
  } else {
    std::memcpy(&bits, &value, sizeof bits);
  }
  return std::to_string(static_cast<std::int64_t>(bits));
}

std::string joinNames(const std::vector<std::string>& names) {
  std::string out;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i != 0) out += ',';
    out += names[i];
  }
  return out;
}

const char* importModeName(ImportStmt::Mode mode) {
  switch (mode) {
    case ImportStmt::Mode::Qualified:
      return "Qualified";
    case ImportStmt::Mode::Wildcard:
      return "Wildcard";
    case ImportStmt::Mode::Selective:
      return "Selective";
  }
  return "Qualified";
}

const char* asmOperandKindName(AsmOperand::Kind kind) {
  switch (kind) {
    case AsmOperand::Kind::Register:
      return "Register";
    case AsmOperand::Kind::Immediate:
      return "Immediate";
    case AsmOperand::Kind::Memory:
      return "Memory";
    case AsmOperand::Kind::Label:
      return "Label";
  }
  return "Register";
}

const char* asmWidthName(AsmOperand::Width width) {
  switch (width) {
    case AsmOperand::Width::None:
      return "None";
    case AsmOperand::Width::Byte:
      return "Byte";
    case AsmOperand::Width::Word:
      return "Word";
    case AsmOperand::Width::Dword:
      return "Dword";
    case AsmOperand::Width::Qword:
      return "Qword";
  }
  return "None";
}

// One line per node, in pre-order. The interface is deliberately narrow -- the
// fields of a node, then its children -- so a node added to the AST is one
// branch here and nothing else.
class Walker {
 public:
  std::string out;

  void stmt(const std::string& path, const Stmt& node) {
    std::visit(
        [&](const auto& n) {
          using T = std::decay_t<decltype(n)>;
          if constexpr (std::is_same_v<T, ExprStmt>) {
            Line line = start(path, "ExprStmt", node);
            flush(line);
            expr(child(path, "expr"), *n.expr);
          } else if constexpr (std::is_same_v<T, LetStmt>) {
            Line line = start(path, "LetStmt", node);
            text(line, "name", n.name);
            text(line, "kind", tokenKindName(n.kind));
            type(line, "type", n.type);
            flag(line, "public", n.isPublic);
            doc(line, n.doc);
            flush(line);
            if (n.init) expr(child(path, "init"), *n.init);
          } else if constexpr (std::is_same_v<T, FnDeclStmt>) {
            fnDecl(path, "FnDeclStmt", node, n);
          } else if constexpr (std::is_same_v<T, StructDeclStmt>) {
            Line line = start(path, "StructDeclStmt", node);
            text(line, "name", n.name);
            text(line, "typeParams", joinNames(n.typeParams));
            doc(line, n.doc);
            flush(line);
            structFields(path, n.fields);
            annotationUses(path, n.annotations);
          } else if constexpr (std::is_same_v<T, EnumDeclStmt>) {
            Line line = start(path, "EnumDeclStmt", node);
            text(line, "name", n.name);
            doc(line, n.doc);
            flush(line);
            for (std::size_t i = 0; i < n.members.size(); ++i) {
              const EnumMember& member = n.members[i];
              Line memberLine = record(indexed(path, "member", i), "EnumMember");
              text(memberLine, "name", member.name);
              number(memberLine, "value", member.value);
              at(memberLine, member.line, member.col);
              doc(memberLine, member.doc);
              flush(memberLine);
            }
            annotationUses(path, n.annotations);
          } else if constexpr (std::is_same_v<T, AnnotationDeclStmt>) {
            Line line = start(path, "AnnotationDeclStmt", node);
            text(line, "name", n.name);
            doc(line, n.doc);
            flush(line);
            structFields(path, n.fields);
          } else if constexpr (std::is_same_v<T, BlockStmt>) {
            Line line = start(path, "BlockStmt", node);
            flush(line);
            for (std::size_t i = 0; i < n.stmts.size(); ++i) {
              if (!n.stmts[i]) {
                hole(indexed(path, "stmt", i));
                continue;
              }
              stmt(indexed(path, "stmt", i), *n.stmts[i]);
            }
          } else if constexpr (std::is_same_v<T, IfStmt>) {
            Line line = start(path, "IfStmt", node);
            flush(line);
            expr(child(path, "cond"), *n.condition);
            optionalStmt(child(path, "then"), n.thenBranch);
            optionalStmt(child(path, "else"), n.elseBranch);
          } else if constexpr (std::is_same_v<T, WhileStmt>) {
            Line line = start(path, "WhileStmt", node);
            text(line, "label", n.label);
            flush(line);
            expr(child(path, "cond"), *n.condition);
            stmt(child(path, "body"), *n.body);
          } else if constexpr (std::is_same_v<T, DoWhileStmt>) {
            Line line = start(path, "DoWhileStmt", node);
            text(line, "label", n.label);
            flush(line);
            stmt(child(path, "body"), *n.body);
            expr(child(path, "cond"), *n.condition);
          } else if constexpr (std::is_same_v<T, ForStmt>) {
            Line line = start(path, "ForStmt", node);
            text(line, "label", n.label);
            flush(line);
            optionalStmt(child(path, "init"), n.init);
            optionalExpr(child(path, "cond"), n.condition);
            optionalExpr(child(path, "step"), n.step);
            stmt(child(path, "body"), *n.body);
          } else if constexpr (std::is_same_v<T, ForInStmt>) {
            Line line = start(path, "ForInStmt", node);
            text(line, "var", n.var);
            text(line, "valueVar", n.valueVar);
            text(line, "label", n.label);
            flush(line);
            expr(child(path, "iterable"), *n.iterable);
            stmt(child(path, "body"), *n.body);
          } else if constexpr (std::is_same_v<T, BreakStmt>) {
            Line line = start(path, "BreakStmt", node);
            text(line, "label", n.label);
            flush(line);
          } else if constexpr (std::is_same_v<T, ContinueStmt>) {
            Line line = start(path, "ContinueStmt", node);
            text(line, "label", n.label);
            flush(line);
          } else if constexpr (std::is_same_v<T, ReturnStmt>) {
            Line line = start(path, "ReturnStmt", node);
            flush(line);
            optionalExpr(child(path, "value"), n.value);
          } else if constexpr (std::is_same_v<T, ImportStmt>) {
            Line line = start(path, "ImportStmt", node);
            text(line, "module", n.module);
            text(line, "mode", importModeName(n.mode));
            text(line, "alias", n.alias);
            text(line, "names", joinNames(n.names));
            doc(line, n.doc);
            flush(line);
          } else if constexpr (std::is_same_v<T, SwitchStmt>) {
            Line line = start(path, "SwitchStmt", node);
            flush(line);
            expr(child(path, "subject"), *n.subject);
            for (std::size_t i = 0; i < n.cases.size(); ++i) {
              const SwitchCase& entry = n.cases[i];
              Line caseLine = record(indexed(path, "case", i), "SwitchCase");
              flush(caseLine);
              for (std::size_t j = 0; j < entry.values.size(); ++j) {
                expr(indexed(indexed(path, "case", i), "value", j), *entry.values[j]);
              }
              stmt(child(indexed(path, "case", i), "body"), *entry.body);
            }
            optionalStmt(child(path, "default"), n.defaultBody);
          } else if constexpr (std::is_same_v<T, MatchStmt>) {
            Line line = start(path, "MatchStmt", node);
            flush(line);
            expr(child(path, "subject"), *n.subject);
            matchArms(path, n.arms);
            optionalStmt(child(path, "default"), n.defaultBody);
          } else if constexpr (std::is_same_v<T, DeferStmt>) {
            Line line = start(path, "DeferStmt", node);
            flush(line);
            stmt(child(path, "body"), *n.body);
          } else if constexpr (std::is_same_v<T, ExternBlockStmt>) {
            Line line = start(path, "ExternBlockStmt", node);
            text(line, "abi", n.abi);
            doc(line, n.doc);
            flush(line);
            for (std::size_t i = 0; i < n.decls.size(); ++i) {
              fnDecl(indexed(path, "decl", i), "FnDeclStmt", node, n.decls[i]);
            }
          }
        },
        node.node);
  }

  void expr(const std::string& path, const Expr& node) {
    std::visit(
        [&](const auto& n) {
          using T = std::decay_t<decltype(n)>;
          if constexpr (std::is_same_v<T, LiteralExpr>) {
            Line line = start(path, "LiteralExpr", node);
            value(line, n.value);
            flush(line);
          } else if constexpr (std::is_same_v<T, InterpExpr>) {
            Line line = start(path, "InterpExpr", node);
            number(line, "parts", static_cast<long long>(n.parts.size()));
            flush(line);
            for (std::size_t i = 0; i < n.parts.size(); ++i) {
              const InterpPart& part = n.parts[i];
              Line partLine = record(indexed(path, "part", i), "InterpPart");
              text(partLine, "kind", part.isText() ? "lit" : "expr");
              at(partLine, part.line, part.col);
              if (part.isText()) text(partLine, "text", part.text());
              flush(partLine);
              if (!part.isText()) expr(child(indexed(path, "part", i), "expr"), *part.expr());
            }
          } else if constexpr (std::is_same_v<T, VariableExpr>) {
            Line line = start(path, "VariableExpr", node);
            text(line, "name", n.name);
            flush(line);
          } else if constexpr (std::is_same_v<T, ArrayExpr>) {
            Line line = start(path, "ArrayExpr", node);
            flush(line);
            for (std::size_t i = 0; i < n.elements.size(); ++i) {
              expr(indexed(path, "element", i), *n.elements[i]);
            }
          } else if constexpr (std::is_same_v<T, MapExpr>) {
            Line line = start(path, "MapExpr", node);
            flush(line);
            for (std::size_t i = 0; i < n.entries.size(); ++i) {
              const MapEntry& entry = n.entries[i];
              Line entryLine = record(indexed(path, "entry", i), "MapEntry");
              text(entryLine, "kind", entry.isComputed() ? "computed" : "literal");
              if (!entry.isComputed()) text(entryLine, "key", entry.literalKey());
              flush(entryLine);
              if (entry.isComputed()) expr(child(indexed(path, "entry", i), "key"), *entry.keyExpr());
              expr(child(indexed(path, "entry", i), "value"), *entry.value);
            }
          } else if constexpr (std::is_same_v<T, StructLitExpr>) {
            Line line = start(path, "StructLitExpr", node);
            text(line, "type", n.typeName);
            typeRefs(line, "typeArgs", n.typeArgs);
            flush(line);
            for (std::size_t i = 0; i < n.entries.size(); ++i) {
              const StructLitEntry& entry = n.entries[i];
              Line entryLine = record(indexed(path, "entry", i), "StructLitEntry");
              text(entryLine, "name", entry.name);
              flush(entryLine);
              expr(child(indexed(path, "entry", i), "value"), *entry.value);
            }
          } else if constexpr (std::is_same_v<T, UnaryExpr>) {
            Line line = start(path, "UnaryExpr", node);
            text(line, "op", tokenKindName(n.op));
            at(line, "opAt", n.opLine, n.opCol);
            flush(line);
            expr(child(path, "operand"), *n.operand);
          } else if constexpr (std::is_same_v<T, BinaryExpr>) {
            Line line = start(path, "BinaryExpr", node);
            text(line, "op", tokenKindName(n.op));
            at(line, "opAt", n.opLine, n.opCol);
            flush(line);
            expr(child(path, "lhs"), *n.lhs);
            expr(child(path, "rhs"), *n.rhs);
          } else if constexpr (std::is_same_v<T, AssignExpr>) {
            Line line = start(path, "AssignExpr", node);
            text(line, "op", tokenKindName(n.op));
            at(line, "opAt", n.opLine, n.opCol);
            flag(line, "postfix", n.postfix);
            flush(line);
            expr(child(path, "target"), *n.target);
            optionalExpr(child(path, "value"), n.value);
          } else if constexpr (std::is_same_v<T, TernaryExpr>) {
            Line line = start(path, "TernaryExpr", node);
            flush(line);
            expr(child(path, "cond"), *n.condition);
            expr(child(path, "then"), *n.thenExpr);
            expr(child(path, "else"), *n.elseExpr);
          } else if constexpr (std::is_same_v<T, CallExpr>) {
            Line line = start(path, "CallExpr", node);
            number(line, "args", static_cast<long long>(n.args.size()));
            typeRefs(line, "typeArgs", n.typeArgs);
            flush(line);
            expr(child(path, "callee"), *n.callee);
            for (std::size_t i = 0; i < n.args.size(); ++i) {
              expr(indexed(path, "arg", i), *n.args[i]);
            }
          } else if constexpr (std::is_same_v<T, IndexExpr>) {
            Line line = start(path, "IndexExpr", node);
            flush(line);
            expr(child(path, "object"), *n.object);
            expr(child(path, "index"), *n.index);
          } else if constexpr (std::is_same_v<T, SliceExpr>) {
            Line line = start(path, "SliceExpr", node);
            flush(line);
            expr(child(path, "object"), *n.object);
            optionalExpr(child(path, "start"), n.start);
            optionalExpr(child(path, "end"), n.end);
            optionalExpr(child(path, "step"), n.step);
          } else if constexpr (std::is_same_v<T, MemberExpr>) {
            Line line = start(path, "MemberExpr", node);
            text(line, "name", n.name);
            flag(line, "safe", n.safe);
            flush(line);
            expr(child(path, "object"), *n.object);
          } else if constexpr (std::is_same_v<T, NonNullExpr>) {
            Line line = start(path, "NonNullExpr", node);
            flush(line);
            expr(child(path, "operand"), *n.operand);
          } else if constexpr (std::is_same_v<T, AsExpr>) {
            Line line = start(path, "AsExpr", node);
            type(line, "type", n.type);
            flush(line);
            expr(child(path, "operand"), *n.operand);
          } else if constexpr (std::is_same_v<T, AwaitExpr>) {
            Line line = start(path, "AwaitExpr", node);
            flush(line);
            expr(child(path, "operand"), *n.operand);
          } else if constexpr (std::is_same_v<T, SpawnExpr>) {
            Line line = start(path, "SpawnExpr", node);
            flush(line);
            expr(child(path, "operand"), *n.operand);
          } else if constexpr (std::is_same_v<T, YieldExpr>) {
            Line line = start(path, "YieldExpr", node);
            flush(line);
          } else if constexpr (std::is_same_v<T, RangeExpr>) {
            Line line = start(path, "RangeExpr", node);
            flag(line, "inclusive", n.inclusive);
            flush(line);
            expr(child(path, "start"), *n.start);
            expr(child(path, "end"), *n.end);
          } else if constexpr (std::is_same_v<T, TryExpr>) {
            Line line = start(path, "TryExpr", node);
            flush(line);
            expr(child(path, "operand"), *n.operand);
          } else if constexpr (std::is_same_v<T, CatchExpr>) {
            Line line = start(path, "CatchExpr", node);
            flush(line);
            expr(child(path, "operand"), *n.operand);
            expr(child(path, "fallback"), *n.fallback);
          } else if constexpr (std::is_same_v<T, LambdaExpr>) {
            Line line = start(path, "LambdaExpr", node);
            text(line, "name", n.name);
            type(line, "ret", n.returnType);
            text(line, "owner", n.ownerClass);
            flag(line, "async", n.isAsync);
            flush(line);
            params(path, n.params);
            Line bodyLine = start(child(path, "body"), "BlockStmt", node);
            flush(bodyLine);
            for (std::size_t i = 0; i < n.body->stmts.size(); ++i) {
              if (!n.body->stmts[i]) {
                hole(indexed(child(path, "body"), "stmt", i));
                continue;
              }
              stmt(indexed(child(path, "body"), "stmt", i), *n.body->stmts[i]);
            }
          } else if constexpr (std::is_same_v<T, MatchExpr>) {
            Line line = start(path, "MatchExpr", node);
            flush(line);
            expr(child(path, "subject"), *n.subject);
            matchArms(path, n.arms);
            optionalExpr(child(path, "default"), n.defaultValue);
          }
        },
        node.node);
  }

 private:
  using Line = std::string;

  static std::string child(const std::string& path, const char* field) {
    return path + "." + field;
  }

  static std::string indexed(const std::string& path, const char* field, std::size_t index) {
    return path + "." + field + "." + std::to_string(index);
  }

  Line start(const std::string& path, const char* kind, const Stmt& node) const {
    return start(path, kind, node.line, node.col);
  }

  Line start(const std::string& path, const char* kind, const Expr& node) const {
    return start(path, kind, node.line, node.col);
  }

  Line start(const std::string& path, const char* kind, int lineValue, int col) const {
    Line line = record(path, kind);
    at(line, lineValue, col);
    return line;
  }

  // A record the AST carries without a position of its own (a parameter, a map
  // entry, an arm) prints no `at=`: an invented position would be a claim the
  // parser never made.
  static Line record(const std::string& path, const char* kind) {
    Line line = path;
    line += '\t';
    line += kind;
    return line;
  }

  void at(Line& line, int lineValue, int col) const { at(line, "at", lineValue, col); }

  static void at(Line& line, const char* field, int lineValue, int col) {
    line += '\t';
    line += field;
    line += '=';
    line += std::to_string(lineValue);
    line += ':';
    line += std::to_string(col);
  }

  static void text(Line& line, const char* field, const std::string& value) {
    line += '\t';
    line += field;
    line += '=';
    line += dumpEscape(value);
  }

  static void number(Line& line, const char* field, long long value) {
    line += '\t';
    line += field;
    line += '=';
    line += std::to_string(value);
  }

  static void flag(Line& line, const char* field, bool value) {
    line += '\t';
    line += field;
    line += '=';
    line += value ? '1' : '0';
  }

  // An absent annotation prints an empty field, never `any`: the port must be
  // able to tell `let x` from `let x: any`.
  static void type(Line& line, const char* field, const TypeRef& value) {
    text(line, field, value.isPresent() ? describeType(value) : std::string());
  }

  static void typeRefs(Line& line, const char* field, const std::vector<TypeRef>& list) {
    std::string names;
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (i != 0) names += ',';
      names += describeType(list[i]);
    }
    text(line, field, names);
  }

  // A doc comment is optional metadata: a declaration without one prints
  // neither field, and one with it prints its text and where it started.
  static void doc(Line& line, const DocComment& value) {
    if (value.empty()) return;
    text(line, "doc", value.text);
    at(line, "docAt", value.line, value.col);
  }

  static void value(Line& line, const Value& literal) {
    text(line, "lit", literal.typeName());
    if (literal.isNil()) return;
    if (literal.isBool()) {
      flag(line, "b", literal.asBool());
      return;
    }
    if (literal.isInt()) {
      number(line, "i", static_cast<long long>(literal.asInt()));
      return;
    }
    if (literal.isDouble()) {
      text(line, "bits", bitPattern(false, literal.asDouble()));
      return;
    }
    if (literal.isFloat()) {
      text(line, "bits", bitPattern(true, literal.asFloat()));
      return;
    }
    if (literal.isStr()) {
      text(line, "s", literal.asStr());
      return;
    }
    // No other literal reaches the AST today; repr() keeps the dump total if
    // one ever does instead of printing nothing.
    text(line, "repr", literal.repr());
  }

  // A null statement in a block is a hole: the parser only leaves one while it
  // rewires a block, and the compiler skips it (`if (!child) continue`). The
  // dump names it so the self-hosted parser cannot reproduce the hole by
  // accident -- or hide one behind a shorter list.
  void hole(const std::string& path) {
    Line line = path;
    line += "\tNull";
    line += '\n';
    out += line;
  }

  void flush(Line& line) {
    out += line;
    out += '\n';
  }

  void optionalStmt(const std::string& path, const StmtPtr& node) {
    if (node) stmt(path, *node);
  }

  void optionalExpr(const std::string& path, const ExprPtr& node) {
    if (node) expr(path, *node);
  }

  void params(const std::string& path, const std::vector<Param>& list) {
    for (std::size_t i = 0; i < list.size(); ++i) {
      Line line = record(indexed(path, "param", i), "Param");
      text(line, "name", list[i].name);
      type(line, "type", list[i].type);
      flag(line, "variadic", list[i].variadic);
      flush(line);
    }
  }

  void annotationUses(const std::string& path, const std::vector<AnnotationUse>& list) {
    for (std::size_t i = 0; i < list.size(); ++i) {
      const AnnotationUse& use = list[i];
      Line line = record(indexed(path, "annotation", i), "AnnotationUse");
      text(line, "name", use.name);
      text(line, "module", use.module);
      at(line, use.line, use.col);
      flush(line);
      for (std::size_t j = 0; j < use.arguments.size(); ++j) {
        const AnnotationArgument& argument = use.arguments[j];
        Line argumentLine =
            record(indexed(indexed(path, "annotation", i), "arg", j), "AnnotationArgument");
        text(argumentLine, "name", argument.name);
        at(argumentLine, argument.line, argument.col);
        flush(argumentLine);
        if (argument.value) {
          expr(child(indexed(indexed(path, "annotation", i), "arg", j), "value"), *argument.value);
        }
      }
    }
  }

  void structFields(const std::string& path, const std::vector<StructField>& list,
                    const char* fieldName = "field") {
    for (std::size_t i = 0; i < list.size(); ++i) {
      const StructField& field = list[i];
      Line line = record(indexed(path, fieldName, i), "StructField");
      text(line, "name", field.name);
      type(line, "type", field.type);
      at(line, field.line, field.col);
      doc(line, field.doc);
      flush(line);
      if (field.initializer) {
        expr(child(indexed(path, fieldName, i), "init"), *field.initializer);
      }
    }
  }

  void fnDecl(const std::string& path, const char* kind, const Stmt& position,
              const FnDeclStmt& node) {
    Line line = start(path, kind, position);
    text(line, "name", node.name);
    type(line, "ret", node.returnType);
    flag(line, "native", node.isNative);
    flag(line, "mustUse", node.mustUse);
    flag(line, "test", node.isTest);
    flag(line, "cVariadic", node.cVariadic);
    flag(line, "ctor", node.isClassConstructor);
    flag(line, "async", node.isAsync);
    flag(line, "asm", node.isAsm);
    flag(line, "export", node.isExport);
    flag(line, "public", node.isPublic);
    flag(line, "deprecated", node.deprecation.present);
    flag(line, "forRemoval", node.deprecation.forRemoval);
    text(line, "typeParams", joinNames(node.typeParams));
    text(line, "parent", node.classParent);
    text(line, "ancestors", joinNames(node.classAncestors));
    text(line, "interfaces", joinNames(node.classInterfaces));
    doc(line, node.doc);
    flush(line);

    params(path, node.params);
    optionalStmt(child(path, "body"), node.body);
    annotationUses(path, node.annotations);
    structFields(path, node.classFields, "classField");
    for (std::size_t i = 0; i < node.classMethods.size(); ++i) {
      const ClassMethodSig& method = node.classMethods[i];
      Line methodLine = record(indexed(path, "classMethod", i), "ClassMethodSig");
      text(methodLine, "name", method.name);
      type(methodLine, "ret", method.returnType);
      flag(methodLine, "async", method.isAsync);
      flush(methodLine);
      params(indexed(path, "classMethod", i), method.params);
    }
    if (node.classInfo) {
      classInfo(child(path, "classInfo"), *node.classInfo);
    }
    for (std::size_t i = 0; i < node.asmBody.size(); ++i) {
      const AsmInstruction& instruction = node.asmBody[i];
      Line instructionLine = record(indexed(path, "asm", i), "AsmInstruction");
      text(instructionLine, "mnemonic", instruction.mnemonic);
      text(instructionLine, "label", instruction.label);
      at(instructionLine, instruction.line, instruction.col);
      flush(instructionLine);
      for (std::size_t j = 0; j < instruction.operands.size(); ++j) {
        const AsmOperand& operand = instruction.operands[j];
        Line operandLine =
            record(indexed(indexed(path, "asm", i), "operand", j), "AsmOperand");
        text(operandLine, "kind", asmOperandKindName(operand.kind));
        text(operandLine, "name", operand.name);
        number(operandLine, "imm", static_cast<long long>(operand.imm));
        text(operandLine, "base", operand.base);
        text(operandLine, "index", operand.index);
        number(operandLine, "scale", operand.scale);
        number(operandLine, "disp", static_cast<long long>(operand.disp));
        text(operandLine, "width", asmWidthName(operand.width));
        flush(operandLine);
      }
    }
  }

  void classInfo(const std::string& path, const ClassInfo& node) {
    Line line = record(path, "ClassInfo");
    text(line, "name", node.name);
    text(line, "parent", node.parent);
    text(line, "interfaces", joinNames(node.interfaces));
    text(line, "ancestors", joinNames(node.ancestors));
    flag(line, "resolved", node.resolved);
    at(line, node.line, node.col);
    doc(line, node.doc);
    flush(line);
    structFields(path, node.fields);
    for (std::size_t i = 0; i < node.methods.size(); ++i) {
      const ClassMethodInfo& method = node.methods[i];
      Line methodLine = record(indexed(path, "method", i), "ClassMethodInfo");
      text(methodLine, "name", method.name);
      type(methodLine, "ret", method.returnType);
      text(methodLine, "owner", method.ownerClass);
      flag(methodLine, "async", method.isAsync);
      flag(methodLine, "override", method.isOverride);
      flag(methodLine, "callsSuperInit", method.callsSuperInit);
      at(methodLine, method.line, method.col);
      doc(methodLine, method.doc);
      flush(methodLine);
      params(indexed(path, "method", i), method.params);
      optionalStmt(child(indexed(path, "method", i), "body"), method.body);
    }
  }

  void matchArms(const std::string& path, const std::vector<MatchArm>& arms) {
    for (std::size_t i = 0; i < arms.size(); ++i) {
      const std::string armPath = indexed(path, "arm", i);
      Line line = record(armPath, "MatchArm");
      flush(line);
      for (std::size_t j = 0; j < arms[i].patterns.size(); ++j) {
        pattern(indexed(armPath, "pattern", j), *arms[i].patterns[j]);
      }
      optionalExpr(child(armPath, "guard"), arms[i].guard);
      optionalStmt(child(armPath, "body"), arms[i].body);
      optionalExpr(child(armPath, "value"), arms[i].value);
    }
  }

  void pattern(const std::string& path, const Pattern& node) {
    std::visit(
        [&](const auto& n) {
          using T = std::decay_t<decltype(n)>;
          if constexpr (std::is_same_v<T, LiteralPattern>) {
            Line line = start(path, "LiteralPattern", node.line, node.col);
            flush(line);
            expr(child(path, "value"), *n.value);
          } else if constexpr (std::is_same_v<T, RangePattern>) {
            Line line = start(path, "RangePattern", node.line, node.col);
            flag(line, "inclusive", n.inclusive);
            flush(line);
            expr(child(path, "begin"), *n.begin);
            expr(child(path, "end"), *n.end);
          } else if constexpr (std::is_same_v<T, TypePattern>) {
            Line line = start(path, "TypePattern", node.line, node.col);
            text(line, "name", n.name);
            flush(line);
          } else if constexpr (std::is_same_v<T, ErrorPattern>) {
            Line line = start(path, "ErrorPattern", node.line, node.col);
            text(line, "binding", n.binding);
            flush(line);
          } else if constexpr (std::is_same_v<T, BindingPattern>) {
            Line line = start(path, "BindingPattern", node.line, node.col);
            text(line, "name", n.name);
            flush(line);
          } else if constexpr (std::is_same_v<T, WildcardPattern>) {
            Line line = start(path, "WildcardPattern", node.line, node.col);
            flush(line);
          } else if constexpr (std::is_same_v<T, StructPattern>) {
            Line line = start(path, "StructPattern", node.line, node.col);
            text(line, "type", n.typeName);
            flush(line);
            for (std::size_t i = 0; i < n.fields.size(); ++i) {
              Line fieldLine = record(indexed(path, "field", i), "StructPatternField");
              text(fieldLine, "name", n.fields[i].first);
              flush(fieldLine);
              if (n.fields[i].second) {
                pattern(child(indexed(path, "field", i), "pattern"), *n.fields[i].second);
              }
            }
          } else if constexpr (std::is_same_v<T, ArrayPattern>) {
            Line line = start(path, "ArrayPattern", node.line, node.col);
            flush(line);
            for (std::size_t i = 0; i < n.elements.size(); ++i) {
              pattern(indexed(path, "element", i), *n.elements[i]);
            }
            if (n.rest) pattern(child(path, "rest"), *n.rest);
          }
        },
        node.node);
  }
};

}  // namespace

std::string dumpEscape(const std::string& text) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  out.reserve(text.size());
  for (const unsigned char c : text) {
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\t':
        out += "\\t";
        break;
      case '\r':
        out += "\\r";
        break;
      default:
        if (c >= 0x20 && c < 0x7f) {
          out += static_cast<char>(c);
        } else {
          out += "\\x";
          out += kHex[c >> 4];
          out += kHex[c & 0xf];
        }
    }
  }
  return out;
}

void appendTokenDump(const Token& token, std::string& out) {
  out += std::to_string(token.line);
  out += ':';
  out += std::to_string(token.col);
  out += '\t';
  out += tokenKindName(token.type);
  out += '\t';
  out += dumpEscape(token.lexeme);
  if (token.type == Tok::Int) {
    out += "\tint=";
    out += std::to_string(token.intValue);
  }
  if (token.intNeedsNegation) out += "\tneg=1";
  if (token.type == Tok::Double) out += "\tbits=" + bitPattern(false, token.floatValue);
  if (token.type == Tok::Float) out += "\tbits=" + bitPattern(true, token.floatValue);
  if (!token.parts.empty()) {
    out += "\tparts=";
    out += std::to_string(token.parts.size());
    for (const TokenPart& part : token.parts) {
      out += "\tpart=";
      out += part.isExpr ? "expr" : "lit";
      out += ':';
      out += std::to_string(part.line);
      out += ':';
      out += std::to_string(part.col);
      out += ':';
      out += dumpEscape(part.text);
    }
  }
  if (!token.doc.empty()) {
    out += "\tdoc=";
    out += std::to_string(token.docLine);
    out += ':';
    out += std::to_string(token.docCol);
    out += ':';
    out += dumpEscape(token.doc);
  }
  if (!token.fileDoc.empty()) {
    out += "\tfiledoc=";
    out += std::to_string(token.fileDocLine);
    out += ':';
    out += std::to_string(token.fileDocCol);
    out += ':';
    out += std::to_string(token.fileDocEndLine);
    out += ':';
    out += dumpEscape(token.fileDoc);
  }
  out += '\n';
}

std::string astDump(const Stmt& program) {
  Walker walker;
  walker.stmt("-", program);
  return walker.out;
}
