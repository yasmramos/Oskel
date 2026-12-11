#include "lsp_completion.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <map>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/errors.h"
#include "frontend/ast.h"
#include "frontend/lexer.h"
#include "frontend/parser.h"

namespace lsp_completion {
namespace {

bool isIdentChar(char c) {
  const unsigned char value = static_cast<unsigned char>(c);
  return std::isalnum(value) != 0 || c == '_';
}

bool isPrivateName(const std::string& name) {
  return (!name.empty() && name[0] == '$') || name.rfind("__oskel", 0) == 0;
}

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool startsWithIgnoreCase(const std::string& text, const std::string& prefix) {
  if (text.size() < prefix.size()) return false;
  for (size_t index = 0; index < prefix.size(); ++index) {
    if (lowerAscii(text[index]) != lowerAscii(prefix[index])) return false;
  }
  return true;
}

std::string lineTextAt(const std::string& source, int line) {
  size_t start = 0;
  for (int index = 0; index < line; ++index) {
    const size_t newline = source.find('\n', start);
    if (newline == std::string::npos) return std::string();
    start = newline + 1;
  }
  size_t end = source.find('\n', start);
  if (end == std::string::npos) end = source.size();
  std::string text = source.substr(start, end - start);
  if (!text.empty() && text.back() == '\r') text.pop_back();
  return text;
}

// LSP counts a column in UTF-16 code units; the lexer counts bytes.
int utf16ColumnToByte(const std::string& line, int character) {
  if (character <= 0) return 0;
  int units = 0;
  size_t index = 0;
  while (index < line.size() && units < character) {
    const unsigned char c = static_cast<unsigned char>(line[index]);
    size_t length = 1;
    if ((c & 0x80) == 0) {
      length = 1;
    } else if ((c & 0xE0) == 0xC0) {
      length = 2;
    } else if ((c & 0xF0) == 0xE0) {
      length = 3;
    } else if ((c & 0xF8) == 0xF0) {
      length = 4;
    }
    const int width = length == 4 ? 2 : 1;
    if (units + width > character) break;
    units += width;
    index += length;
  }
  return static_cast<int>(index);
}

// Number of UTF-16 code units in a line, for the end column of an outline
// range.
int utf16Length(const std::string& line) {
  int units = 0;
  size_t index = 0;
  while (index < line.size()) {
    const unsigned char c = static_cast<unsigned char>(line[index]);
    size_t length = 1;
    if ((c & 0x80) == 0) {
      length = 1;
    } else if ((c & 0xE0) == 0xC0) {
      length = 2;
    } else if ((c & 0xF0) == 0xE0) {
      length = 3;
    } else if ((c & 0xF8) == 0xF0) {
      length = 4;
    }
    units += length == 4 ? 2 : 1;
    index += length;
  }
  return units;
}

std::string typeSpelling(const TypeRef& type) {
  if (type.name.empty()) return std::string();
  std::string out = type.name;
  for (const std::string& alternative : type.alternatives) out += " | " + alternative;
  if (type.nullable) out += '?';
  return out;
}

std::vector<std::string> parameterLabels(const std::vector<Param>& params) {
  std::vector<std::string> labels;
  labels.reserve(params.size());
  for (const Param& param : params) {
    std::string label = param.name;
    const std::string type = typeSpelling(param.type);
    if (!type.empty()) label += ": " + type;
    if (param.variadic) label += "...";
    labels.push_back(std::move(label));
  }
  return labels;
}

std::string parameterList(const std::vector<Param>& params) {
  const std::vector<std::string> labels = parameterLabels(params);
  std::string out = "(";
  for (size_t index = 0; index < labels.size(); ++index) {
    if (index > 0) out += ", ";
    out += labels[index];
  }
  out += ")";
  return out;
}

std::string functionSignature(const FnDeclStmt& fn) {
  std::string out = "fn " + fn.name + parameterList(fn.params);
  const std::string result = typeSpelling(fn.returnType);
  if (!result.empty()) out += ": " + result;
  return out;
}

std::string methodSignature(const ClassMethodSig& method) {
  std::string out = "fn " + method.name + parameterList(method.params);
  const std::string result = typeSpelling(method.returnType);
  if (!result.empty()) out += ": " + result;
  return out;
}

std::string methodSignature(const ClassMethodInfo& method) {
  std::string out = "fn " + method.name + parameterList(method.params);
  const std::string result = typeSpelling(method.returnType);
  if (!result.empty()) out += ": " + result;
  return out;
}

int braceEndLine(const std::vector<Token>& tokens, int startLine, int startCol) {
  bool seen = false;
  int depth = 0;
  for (const Token& token : tokens) {
    if (!seen) {
      if (token.line < startLine || (token.line == startLine && token.col < startCol)) continue;
      seen = true;
    }
    if (token.type == Tok::LBrace) {
      ++depth;
    } else if (token.type == Tok::RBrace && depth > 0) {
      --depth;
      if (depth == 0) return token.line;
    }
  }
  return startLine;
}

struct NamePosition {
  int line = 1;
  int col = 1;
};

NamePosition findNameAfter(const std::vector<Token>& tokens, int startLine, int startCol,
                           const std::string& name) {
  for (const Token& token : tokens) {
    if (token.line < startLine || (token.line == startLine && token.col < startCol)) continue;
    if (token.type == Tok::Ident && token.lexeme == name) return {token.line, token.col};
  }
  return {startLine, startCol};
}

NamePosition parameterPosition(const std::vector<Token>& tokens, int fnLine, int fnCol,
                               const std::string& name) {
  if (name == "self") return {fnLine, fnCol};
  bool seenFn = false;
  bool seenParen = false;
  bool atParamStart = false;
  int depth = 0;
  for (const Token& token : tokens) {
    if (!seenFn) {
      if (token.line < fnLine || (token.line == fnLine && token.col < fnCol)) continue;
      if (token.type != Tok::Fn) continue;
      seenFn = true;
      continue;
    }
    if (!seenParen) {
      if (token.type == Tok::LParen) {
        seenParen = true;
        depth = 1;
        atParamStart = true;
      }
      continue;
    }
    if (token.type == Tok::LParen) {
      ++depth;
      continue;
    }
    if (token.type == Tok::RParen) {
      --depth;
      if (depth == 0) break;
      continue;
    }
    if (depth != 1) continue;
    if (token.type == Tok::Comma) {
      atParamStart = true;
      continue;
    }
    if (!atParamStart) continue;
    atParamStart = false;
    if (token.type == Tok::Ident && token.lexeme == name) return {token.line, token.col};
  }
  return {fnLine, fnCol};
}

const Token* tokenAt(const std::vector<Token>& tokens, int line, int col) {
  for (const Token& token : tokens) {
    if (token.line != line) continue;
    const int length = std::max(1, static_cast<int>(token.lexeme.size()));
    if (col >= token.col && col < token.col + length) return &token;
  }
  for (const Token& token : tokens) {
    if (token.line != line) continue;
    const int length = std::max(1, static_cast<int>(token.lexeme.size()));
    if (col == token.col + length) return &token;
  }
  return nullptr;
}

int tokenIndex(const std::vector<Token>& tokens, const Token* token) {
  for (size_t index = 0; index < tokens.size(); ++index) {
    if (&tokens[index] == token) return static_cast<int>(index);
  }
  return -1;
}

const Token* previousToken(const std::vector<Token>& tokens, const Token* token) {
  const int index = tokenIndex(tokens, token);
  return index > 0 ? &tokens[static_cast<size_t>(index - 1)] : nullptr;
}

const Token* nextToken(const std::vector<Token>& tokens, const Token* token) {
  const int index = tokenIndex(tokens, token);
  return index >= 0 && index + 1 < static_cast<int>(tokens.size())
             ? &tokens[static_cast<size_t>(index + 1)]
             : nullptr;
}

struct Symbol {
  std::string label;
  std::string detail;
  int kind = Text;
  std::vector<Item> members;
  std::vector<std::string> parameters;
  int line = 1;
  int col = 1;
  int endLine = 1;
  int nameLine = 1;
  int nameCol = 1;
};

struct Context {
  int cursorLine = 1;
  const FnDeclStmt* enclosingFn = nullptr;
  int enclosingFnLine = 0;
  int enclosingFnCol = 0;
  int enclosingSpan = INT_MAX;
  int enclosingClass = -1;
  std::vector<Item> locals;
  std::map<std::string, std::string> types;
};

void addLocal(Context& context, const std::string& name, const std::string& type,
              const char* fallback, int line = 0, int col = 0) {
  if (name.empty()) return;
  Item item;
  item.label = name;
  item.detail = type.empty() ? fallback : type;
  item.kind = Variable;
  item.line = line;
  item.col = col;
  item.role = fallback;
  context.locals.push_back(std::move(item));
  if (!type.empty()) context.types[name] = type;
}

void addFields(const std::vector<StructField>& fields, std::vector<Item>& members,
               const std::string& owner) {
  for (const StructField& field : fields) {
    Item item;
    item.label = field.name;
    item.detail = typeSpelling(field.type);
    item.kind = Field;
    item.line = field.line;
    item.col = field.col;
    item.role = "field";
    item.owner = owner;
    members.push_back(std::move(item));
  }
}

void addClassMethods(const std::vector<ClassMethodSig>& methods, std::vector<Item>& members,
                     const std::string& owner) {
  for (const ClassMethodSig& method : methods) {
    Item item;
    item.label = method.name;
    item.detail = methodSignature(method);
    item.kind = Method;
    item.role = "method";
    item.owner = owner;
    item.parameters = parameterLabels(method.params);
    members.push_back(std::move(item));
  }
}

void addClassInfoMethods(const std::vector<ClassMethodInfo>& methods, std::vector<Item>& members,
                         const std::string& owner) {
  for (const ClassMethodInfo& method : methods) {
    Item item;
    item.label = method.name;
    item.detail = methodSignature(method);
    item.kind = Method;
    item.line = method.line;
    item.col = method.col;
    item.role = "method";
    item.owner = owner;
    item.parameters = parameterLabels(method.params);
    members.push_back(std::move(item));
  }
}

std::vector<Item> methods(std::initializer_list<const char*> names) {
  std::vector<Item> items;
  items.reserve(names.size());
  for (const char* name : names) items.push_back({name, "builtin method", Method});
  return items;
}

std::vector<Item> arrayMethods() {
  return methods({"push",   "pop",  "shift",    "unshift", "insert", "removeAt", "slice",
                  "concat", "join", "contains", "indexOf", "map",    "filter",   "each",
                  "find",   "any",  "all",      "reduce",  "sum",    "reversed", "clone",
                  "clear",  "sort", "sorted",   "length"});
}

std::vector<Item> stringMethods() {
  return methods({"upper",    "lower",        "trim",     "trimStart", "trimEnd",
                  "contains", "startsWith",   "endsWith", "indexOf",   "substr",
                  "reversed", "repeat",       "split",    "lines",     "chars",
                  "replace",  "replaceFirst", "padStart", "padEnd",    "length"});
}

std::vector<Item> mapMethods() {
  return methods({"keys", "values", "entries", "has", "get", "set", "delete", "clear", "merge",
                  "clone", "length"});
}

std::vector<Item> rangeMethods() { return methods({"toArray", "contains", "length"}); }

std::string baseType(std::string type) {
  const size_t generic = type.find('<');
  if (generic != std::string::npos) type.erase(generic);
  const size_t unionBar = type.find('|');
  if (unionBar != std::string::npos) type.erase(unionBar);
  while (!type.empty() && (type.back() == '?' || type.back() == ' ' || type.back() == '\t')) {
    type.pop_back();
  }
  size_t start = 0;
  while (start < type.size() && (type[start] == ' ' || type[start] == '\t')) ++start;
  return type.substr(start);
}

std::vector<Item> membersOf(const std::string& type,
                            const std::map<std::string, const Symbol*>& typeByName) {
  const std::string base = baseType(type);
  const auto found = typeByName.find(base);
  if (found != typeByName.end()) return found->second->members;
  if (base == "array") return arrayMethods();
  if (base == "string") return stringMethods();
  if (base == "map") return mapMethods();
  if (base == "range") return rangeMethods();
  return {};
}

void collectTopLevel(const Stmt& program, const std::vector<Token>& tokens, Context& context,
                     std::vector<Symbol>& symbols, bool includePrivate = false) {
  const auto* block = std::get_if<BlockStmt>(&program.node);
  if (block == nullptr) return;

  for (const StmtPtr& child : block->stmts) {
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (!includePrivate && !fn->isClassConstructor && isPrivateName(fn->name)) continue;
      Symbol symbol;
      symbol.line = child->line;
      symbol.col = child->col;
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      if (fn->isClassConstructor) {
        symbol.label = fn->classInfo != nullptr ? fn->classInfo->name : fn->name;
        symbol.detail = "class " + symbol.label;
        symbol.kind = Class;
        if (fn->classInfo != nullptr) {
          addFields(fn->classInfo->fields, symbol.members, symbol.label);
          addClassInfoMethods(fn->classInfo->methods, symbol.members, symbol.label);
        } else {
          addFields(fn->classFields, symbol.members, symbol.label);
          addClassMethods(fn->classMethods, symbol.members, symbol.label);
        }
      } else {
        symbol.label = fn->name;
        symbol.detail = fn->isAsm ? "asm " + functionSignature(*fn)
                                  : (fn->isNative ? "extern " + functionSignature(*fn)
                                                  : functionSignature(*fn));
        symbol.kind = Function;
      }
      symbol.parameters = parameterLabels(fn->params);
      const NamePosition name = findNameAfter(tokens, child->line, child->col, symbol.label);
      symbol.nameLine = name.line;
      symbol.nameCol = name.col;
      const size_t index = symbols.size();
      symbols.push_back(std::move(symbol));
      if (context.cursorLine >= child->line && context.cursorLine <= symbols.back().endLine) {
        const int span = symbols.back().endLine - child->line;
        if (span < context.enclosingSpan) {
          context.enclosingSpan = span;
          context.enclosingFn = fn;
          context.enclosingFnLine = child->line;
          context.enclosingFnCol = child->col;
          context.enclosingClass = fn->isClassConstructor ? static_cast<int>(index) : -1;
        }
      }
      continue;
    }

    if (const auto* structure = std::get_if<StructDeclStmt>(&child->node)) {
      Symbol symbol;
      symbol.label = structure->name;
      symbol.detail = "struct " + structure->name;
      symbol.kind = Struct;
      symbol.line = child->line;
      symbol.col = child->col;
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      const NamePosition name = findNameAfter(tokens, child->line, child->col, symbol.label);
      symbol.nameLine = name.line;
      symbol.nameCol = name.col;
      addFields(structure->fields, symbol.members, structure->name);
      symbols.push_back(std::move(symbol));
      continue;
    }

    if (const auto* enumeration = std::get_if<EnumDeclStmt>(&child->node)) {
      Symbol symbol;
      symbol.label = enumeration->name;
      symbol.detail = "enum " + enumeration->name;
      symbol.kind = Enum;
      symbol.line = child->line;
      symbol.col = child->col;
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      const NamePosition name = findNameAfter(tokens, child->line, child->col, symbol.label);
      symbol.nameLine = name.line;
      symbol.nameCol = name.col;
      for (const ::EnumMember& member : enumeration->members) {
        Item item;
        item.label = member.name;
        item.detail = "= " + std::to_string(member.value);
        item.kind = EnumMember;
        item.line = member.line;
        item.col = member.col;
        item.role = "enum member";
        item.owner = enumeration->name;
        symbol.members.push_back(std::move(item));
      }
      symbols.push_back(std::move(symbol));
      continue;
    }

    if (const auto* annotation = std::get_if<AnnotationDeclStmt>(&child->node)) {
      Symbol symbol;
      symbol.label = annotation->name;
      symbol.detail = "@interface " + annotation->name;
      symbol.kind = Interface;
      symbol.line = child->line;
      symbol.col = child->col;
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      const NamePosition name = findNameAfter(tokens, child->line, child->col, symbol.label);
      symbol.nameLine = name.line;
      symbol.nameCol = name.col;
      addFields(annotation->fields, symbol.members, annotation->name);
      symbols.push_back(std::move(symbol));
      continue;
    }

    if (const auto* binding = std::get_if<LetStmt>(&child->node)) {
      Symbol symbol;
      symbol.label = binding->name;
      symbol.detail = typeSpelling(binding->type);
      symbol.kind = binding->kind == Tok::Const ? Constant : Variable;
      if (symbol.detail.empty()) {
        symbol.detail =
            binding->kind == Tok::Const ? "const" : (binding->kind == Tok::Let ? "let" : "var");
      }
      symbol.line = child->line;
      symbol.col = child->col;
      const NamePosition name = findNameAfter(tokens, child->line, child->col, symbol.label);
      symbol.nameLine = name.line;
      symbol.nameCol = name.col;
      if (context.cursorLine >= child->line && !binding->type.name.empty()) {
        context.types[binding->name] = typeSpelling(binding->type);
      }
      symbols.push_back(std::move(symbol));
      continue;
    }

    if (const auto* externBlock = std::get_if<ExternBlockStmt>(&child->node)) {
      for (const FnDeclStmt& declaration : externBlock->decls) {
        Symbol symbol;
        symbol.label = declaration.name;
        symbol.detail = "extern \"" + externBlock->abi + "\" " + functionSignature(declaration);
        symbol.kind = Function;
        symbol.parameters = parameterLabels(declaration.params);
        symbol.line = child->line;
        symbol.col = child->col;
        const NamePosition name = findNameAfter(tokens, child->line, child->col, symbol.label);
        symbol.nameLine = name.line;
        symbol.nameCol = name.col;
        symbols.push_back(std::move(symbol));
      }
      continue;
    }

    if (const auto* import = std::get_if<ImportStmt>(&child->node)) {
      if (import->mode == ImportStmt::Mode::Qualified && !import->alias.empty()) {
        Symbol symbol;
        symbol.label = import->alias;
        symbol.detail = "module " + import->module;
        symbol.kind = Module;
        symbol.line = child->line;
        symbol.col = child->col;
        const NamePosition name = findNameAfter(tokens, child->line, child->col, symbol.label);
        symbol.nameLine = name.line;
        symbol.nameCol = name.col;
        symbols.push_back(std::move(symbol));
      } else if (import->mode == ImportStmt::Mode::Selective) {
        for (const std::string& selected : import->names) {
          Symbol symbol;
          symbol.label = selected;
          symbol.detail = "from " + import->module;
          symbol.kind = Module;
          symbol.line = child->line;
          symbol.col = child->col;
          const NamePosition position =
              findNameAfter(tokens, child->line, child->col, symbol.label);
          symbol.nameLine = position.line;
          symbol.nameCol = position.col;
          symbols.push_back(std::move(symbol));
        }
      }
    }
  }
}

void collectLocals(const Stmt& stmt, const std::vector<Token>& tokens, Context& context) {
  std::visit(
      [&](const auto& node) {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, BlockStmt>) {
          for (const StmtPtr& child : node.stmts) collectLocals(*child, tokens, context);
        } else if constexpr (std::is_same_v<Node, LetStmt>) {
          if (stmt.line <= context.cursorLine) {
            const NamePosition name = findNameAfter(tokens, stmt.line, stmt.col, node.name);
            addLocal(context, node.name, typeSpelling(node.type), "local", name.line, name.col);
          }
        } else if constexpr (std::is_same_v<Node, FnDeclStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, tokens, context);
        } else if constexpr (std::is_same_v<Node, IfStmt>) {
          if (node.thenBranch != nullptr) collectLocals(*node.thenBranch, tokens, context);
          if (node.elseBranch != nullptr) collectLocals(*node.elseBranch, tokens, context);
        } else if constexpr (std::is_same_v<Node, WhileStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, tokens, context);
        } else if constexpr (std::is_same_v<Node, DoWhileStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, tokens, context);
        } else if constexpr (std::is_same_v<Node, ForStmt>) {
          if (node.init != nullptr) collectLocals(*node.init, tokens, context);
          if (node.body != nullptr) collectLocals(*node.body, tokens, context);
        } else if constexpr (std::is_same_v<Node, ForInStmt>) {
          if (stmt.line <= context.cursorLine) {
            const NamePosition var = findNameAfter(tokens, stmt.line, stmt.col, node.var);
            addLocal(context, node.var, std::string(), "loop variable", var.line, var.col);
            if (!node.valueVar.empty()) {
              const NamePosition value = findNameAfter(tokens, stmt.line, stmt.col, node.valueVar);
              addLocal(context, node.valueVar, std::string(), "loop variable", value.line,
                       value.col);
            }
          }
          if (node.body != nullptr) collectLocals(*node.body, tokens, context);
        } else if constexpr (std::is_same_v<Node, SwitchStmt>) {
          for (const SwitchCase& branch : node.cases) {
            if (branch.body != nullptr) collectLocals(*branch.body, tokens, context);
          }
          if (node.defaultBody != nullptr) collectLocals(*node.defaultBody, tokens, context);
        } else if constexpr (std::is_same_v<Node, MatchStmt>) {
          for (const MatchArm& arm : node.arms) {
            if (arm.body != nullptr) collectLocals(*arm.body, tokens, context);
          }
          if (node.defaultBody != nullptr) collectLocals(*node.defaultBody, tokens, context);
        } else if constexpr (std::is_same_v<Node, DeferStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, tokens, context);
        }
      },
      stmt.node);
}

struct Parsed {
  std::vector<Token> tokens;
  StmtPtr program;
  bool ok = false;
};

Parsed parse(const std::string& source, const std::string& name) {
  Parsed parsed;
  try {
    parsed.tokens = lex(source);
  } catch (const CompileError&) {
    return parsed;
  }
  try {
    Parser parser(parsed.tokens, name);
    parsed.program = parser.parseProgram();
    parsed.ok = true;
  } catch (const CompileError&) {
  }
  return parsed;
}

std::string receiverBefore(const std::string& head) {
  size_t end = head.size();
  if (end > 0 && head[end - 1] == '.') --end;
  while (end > 0 && (head[end - 1] == ' ' || head[end - 1] == '\t')) --end;
  size_t start = end;
  while (start > 0 && isIdentChar(head[start - 1])) --start;
  return head.substr(start, end - start);
}

std::vector<Item> builtinItems() {
  static const char* const names[] = {
      "print",      "len",      "str",       "repr",     "int",       "float",      "double",
      "bool",       "type",     "ord",       "chr",      "panic",     "error",      "isError",
      "pcall",      "range",    "input",     "args",     "time",      "clock",      "sleep",
      "random",     "seed",     "cstring",   "buffer",   "cstr",      "byteLen",    "loadByte",
      "storeByte",  "intToPtr", "ptrToInt",  "free",     "floatBits", "bitsFloat",  "doubleBits",
      "bitsDouble", "cErrno",   "cSetErrno", "env",      "exec",      "fsOpen",     "fsRead",
      "fsWrite",    "fsSeek",   "fsClose",   "readFile", "writeFile", "fileExists", "fsRemove",
      "fsRename",   "fsMkdir",  "fsRmdir",   "fsList",   "fsStat",    "fsCwd",      "fsChdir",
      "memSize",    "dlopen",   "dlsym",     "cfn"};
  std::vector<Item> items;
  items.reserve(sizeof(names) / sizeof(names[0]));
  for (const char* name : names) items.push_back({name, "builtin", Function});
  return items;
}

std::vector<Item> keywordItems() {
  std::vector<Item> items;
  for (const std::string& keyword : keywords()) {
    items.push_back({keyword, "keyword", Keyword});
  }
  return items;
}

}  // namespace

std::vector<Item> complete(const std::string& source, const std::string& name, int line,
                           int character) {
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const std::string before = text.substr(0, static_cast<size_t>(byteColumn));

  size_t wordStart = before.size();
  while (wordStart > 0 && isIdentChar(before[wordStart - 1])) --wordStart;
  const std::string prefix = before.substr(wordStart);
  std::string head = before.substr(0, wordStart);
  while (!head.empty() && (head.back() == ' ' || head.back() == '\t')) head.pop_back();

  const bool member = !head.empty() && head.back() == '.';
  const bool annotation = !head.empty() && head.back() == '@';

  Parsed parsed = parse(source, name);
  std::vector<Symbol> symbols;
  Context context;
  context.cursorLine = line + 1;
  if (parsed.ok) {
    collectTopLevel(*parsed.program, parsed.tokens, context, symbols);
    if (context.enclosingFn != nullptr) {
      for (const Param& param : context.enclosingFn->params) {
        const NamePosition position = parameterPosition(parsed.tokens, context.enclosingFnLine,
                                                        context.enclosingFnCol, param.name);
        addLocal(context, param.name, typeSpelling(param.type), "parameter", position.line,
                 position.col);
      }
      if (context.enclosingFn->body != nullptr) {
        collectLocals(*context.enclosingFn->body, parsed.tokens, context);
      }
    }
  }

  std::map<std::string, const Symbol*> typeByName;
  for (const Symbol& symbol : symbols) {
    if (symbol.kind == Class || symbol.kind == Struct || symbol.kind == Enum ||
        symbol.kind == Interface) {
      typeByName.emplace(symbol.label, &symbol);
    }
  }

  std::vector<Item> result;
  std::set<std::string> seen;
  auto add = [&](Item item) {
    if (isPrivateName(item.label)) return;
    if (!startsWithIgnoreCase(item.label, prefix)) return;
    if (!seen.insert(item.label).second) return;
    result.push_back(std::move(item));
  };

  if (member) {
    const std::string receiver = receiverBefore(head);
    std::vector<Item> members;
    if (receiver == "self" && context.enclosingClass >= 0) {
      members = symbols[static_cast<size_t>(context.enclosingClass)].members;
    } else {
      const auto found = context.types.find(receiver);
      if (found != context.types.end()) members = membersOf(found->second, typeByName);
    }
    for (Item& item : members) add(std::move(item));
    return result;
  }

  if (annotation) {
    for (const char* name : {"MustUse", "Deprecated", "Test", "Public"}) {
      add({name, "annotation", Interface});
    }
    for (const Symbol& symbol : symbols) {
      if (symbol.kind == Interface) add({symbol.label, symbol.detail, Interface});
    }
    return result;
  }

  for (const Symbol& symbol : symbols) add({symbol.label, symbol.detail, symbol.kind});
  for (const Item& local : context.locals) add(local);
  for (const Item& keyword : keywordItems()) add(keyword);
  for (const Item& builtin : builtinItems()) add(builtin);
  return result;
}

namespace {

struct Snapshot {
  std::vector<Symbol> symbols;
  Context context;
};

Snapshot snapshotAt(const Parsed& parsed, int cursorLine) {
  Snapshot snapshot;
  snapshot.context.cursorLine = cursorLine;
  collectTopLevel(*parsed.program, parsed.tokens, snapshot.context, snapshot.symbols);
  if (snapshot.context.enclosingClass >= 0) {
    const Symbol& type = snapshot.symbols[static_cast<size_t>(snapshot.context.enclosingClass)];
    addLocal(snapshot.context, "self", type.label, "self");
  }
  const FnDeclStmt* fn = snapshot.context.enclosingFn;
  if (fn != nullptr) {
    for (const Param& param : fn->params) {
      const NamePosition position =
          parameterPosition(parsed.tokens, snapshot.context.enclosingFnLine,
                            snapshot.context.enclosingFnCol, param.name);
      addLocal(snapshot.context, param.name, typeSpelling(param.type), "parameter", position.line,
               position.col);
    }
    if (fn->body != nullptr) collectLocals(*fn->body, parsed.tokens, snapshot.context);
  }
  return snapshot;
}

std::map<std::string, const Symbol*> typeIndex(const std::vector<Symbol>& symbols) {
  std::map<std::string, const Symbol*> index;
  for (const Symbol& symbol : symbols) {
    if (symbol.kind == Class || symbol.kind == Struct || symbol.kind == Enum ||
        symbol.kind == Interface) {
      index.emplace(symbol.label, &symbol);
    }
  }
  return index;
}

Location locationOf(int line, int col, int length) {
  Location location;
  if (line <= 0 || col <= 0) return location;
  location.line = line - 1;
  location.col = col - 1;
  location.endLine = line - 1;
  location.endCol = col - 1 + std::max(1, length);
  location.valid = true;
  return location;
}

Location tokenLocation(const Token& token) {
  return locationOf(token.line, token.col, static_cast<int>(token.lexeme.size()));
}

struct Resolved {
  bool found = false;
  bool renameable = false;
  std::string name;
  std::string detail;
  std::string role;
  std::string owner;
  int kind = Text;
  int declLine = 0;
  int declCol = 0;
  Location range;
};

Resolved fromItem(const Item& item, const Token& token) {
  Resolved resolved;
  resolved.found = true;
  resolved.name = item.label;
  resolved.detail = item.detail;
  resolved.role = item.role;
  resolved.owner = item.owner;
  resolved.kind = item.kind;
  resolved.declLine = item.line;
  resolved.declCol = item.col;
  resolved.range = tokenLocation(token);
  resolved.renameable = item.line > 0 && item.kind != Text;
  return resolved;
}

Resolved fromSymbol(const Symbol& symbol, const Token& token) {
  Resolved resolved;
  resolved.found = true;
  resolved.name = symbol.label;
  resolved.detail = symbol.detail;
  resolved.kind = symbol.kind;
  resolved.declLine = symbol.nameLine;
  resolved.declCol = symbol.nameCol;
  resolved.range = tokenLocation(token);
  resolved.renameable = symbol.nameLine > 0 && symbol.kind != Module;
  return resolved;
}

bool isMemberDeclaration(const Snapshot& snapshot, const Token& token, Resolved& resolved) {
  for (const Symbol& symbol : snapshot.symbols) {
    if (symbol.kind != Class && symbol.kind != Struct && symbol.kind != Enum &&
        symbol.kind != Interface) {
      continue;
    }
    if (token.line < symbol.line || token.line > symbol.endLine) continue;
    for (const Item& member : symbol.members) {
      if (member.label == token.lexeme && member.line == token.line && member.col == token.col) {
        resolved = fromItem(member, token);
        return true;
      }
    }
  }
  return false;
}

std::string typeOfName(const Snapshot& snapshot, const std::string& name) {
  if (name == "self" && snapshot.context.enclosingClass >= 0) {
    return snapshot.symbols[static_cast<size_t>(snapshot.context.enclosingClass)].label;
  }
  const auto local = snapshot.context.types.find(name);
  if (local != snapshot.context.types.end()) return local->second;
  for (const Symbol& symbol : snapshot.symbols) {
    if (symbol.label == name && (symbol.kind == Class || symbol.kind == Struct ||
                                 symbol.kind == Enum || symbol.kind == Interface)) {
      return name;
    }
  }
  return std::string();
}

char enclosingDelimiter(const std::vector<Token>& tokens, const Token* token) {
  int index = tokenIndex(tokens, token) - 1;
  int depth = 0;
  for (; index >= 0; --index) {
    const Tok type = tokens[static_cast<size_t>(index)].type;
    if (type == Tok::RParen || type == Tok::RBracket || type == Tok::RBrace) {
      ++depth;
      continue;
    }
    if (type == Tok::LParen || type == Tok::LBracket || type == Tok::LBrace) {
      if (depth > 0) {
        --depth;
        continue;
      }
      if (type == Tok::LParen) return '(';
      if (type == Tok::LBracket) return '[';
      return '{';
    }
  }
  return 0;
}

std::string literalTypeBefore(const std::vector<Token>& tokens, const Token* token,
                              const std::map<std::string, const Symbol*>& types) {
  int index = tokenIndex(tokens, token) - 1;
  int depth = 0;
  for (; index >= 0; --index) {
    const Tok type = tokens[static_cast<size_t>(index)].type;
    if (type == Tok::RParen || type == Tok::RBracket || type == Tok::RBrace) {
      ++depth;
      continue;
    }
    if (type == Tok::LParen || type == Tok::LBracket || type == Tok::LBrace) {
      if (depth > 0) {
        --depth;
        continue;
      }
      if (type != Tok::LBrace || index == 0) return std::string();
      const Token& previous = tokens[static_cast<size_t>(index - 1)];
      if (previous.type == Tok::Ident && types.count(previous.lexeme) != 0) {
        return previous.lexeme;
      }
      return std::string();
    }
  }
  return std::string();
}

Resolved resolveToken(const Parsed& parsed, const Snapshot& snapshot, const Token& token) {
  Resolved resolved;
  if (token.lexeme.empty()) return resolved;
  if (token.type != Tok::Ident) {
    for (const std::string& keyword : keywords()) {
      if (keyword == token.lexeme) {
        resolved.found = true;
        resolved.name = keyword;
        resolved.detail = "keyword";
        resolved.kind = Keyword;
        resolved.role = "keyword";
        resolved.range = tokenLocation(token);
        return resolved;
      }
    }
    return resolved;
  }

  const auto types = typeIndex(snapshot.symbols);
  const Token* previous = previousToken(parsed.tokens, &token);
  const Token* next = nextToken(parsed.tokens, &token);

  if (token.lexeme == "self" && snapshot.context.enclosingClass >= 0 &&
      (previous == nullptr || (previous->type != Tok::Dot && previous->type != Tok::QuestionDot))) {
    const Symbol& type = snapshot.symbols[static_cast<size_t>(snapshot.context.enclosingClass)];
    Item self;
    self.label = "self";
    self.detail = type.label;
    self.kind = Variable;
    self.role = "self";
    return fromItem(self, token);
  }

  if (previous != nullptr && (previous->type == Tok::Dot || previous->type == Tok::QuestionDot)) {
    const Token* receiver = previousToken(parsed.tokens, previous);
    if (receiver != nullptr && receiver->type == Tok::Ident) {
      const std::string type = typeOfName(snapshot, receiver->lexeme);
      if (!type.empty()) {
        for (const Item& member : membersOf(type, types)) {
          if (member.label == token.lexeme) return fromItem(member, token);
        }
      }
    }
    return resolved;
  }

  if (isMemberDeclaration(snapshot, token, resolved)) return resolved;

  if (next != nullptr && next->type == Tok::Colon && previous != nullptr &&
      (previous->type == Tok::LBrace || previous->type == Tok::Comma) &&
      enclosingDelimiter(parsed.tokens, &token) == '{') {
    const std::string type = literalTypeBefore(parsed.tokens, &token, types);
    if (!type.empty()) {
      for (const Item& member : membersOf(type, types)) {
        if (member.label == token.lexeme) return fromItem(member, token);
      }
    }
    return resolved;
  }

  const Item* local = nullptr;
  for (const Item& item : snapshot.context.locals) {
    if (item.label != token.lexeme) continue;
    if (item.line != 0 && item.line > token.line) continue;
    local = &item;
  }
  if (local != nullptr) return fromItem(*local, token);

  for (const Symbol& symbol : snapshot.symbols) {
    if (symbol.label == token.lexeme) return fromSymbol(symbol, token);
  }

  const Item* enumMember = nullptr;
  for (const Symbol& symbol : snapshot.symbols) {
    if (symbol.kind != Enum) continue;
    for (const Item& member : symbol.members) {
      if (member.label != token.lexeme) continue;
      if (enumMember != nullptr) return resolved;
      enumMember = &member;
    }
  }
  if (enumMember != nullptr) return fromItem(*enumMember, token);

  for (const Item& builtin : builtinItems()) {
    if (builtin.label == token.lexeme) {
      resolved.found = true;
      resolved.name = builtin.label;
      resolved.detail = builtin.detail;
      resolved.kind = builtin.kind;
      resolved.role = "builtin";
      resolved.range = tokenLocation(token);
      return resolved;
    }
  }
  for (const std::string& keyword : keywords()) {
    if (keyword == token.lexeme) {
      resolved.found = true;
      resolved.name = keyword;
      resolved.detail = "keyword";
      resolved.kind = Keyword;
      resolved.role = "keyword";
      resolved.range = tokenLocation(token);
      return resolved;
    }
  }
  return resolved;
}

Resolved resolveAt(const std::string& source, const std::string& name, int line, int character) {
  Parsed parsed = parse(source, name);
  if (!parsed.ok) return {};
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(parsed.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) return {};
  const Snapshot snapshot = snapshotAt(parsed, token->line);
  return resolveToken(parsed, snapshot, *token);
}

bool hasDeclaration(const Resolved& resolved) {
  return resolved.declLine > 0 && resolved.declCol > 0;
}

int enclosingEndLine(const Snapshot& snapshot) {
  if (snapshot.context.enclosingFn == nullptr) return 0;
  for (const Symbol& symbol : snapshot.symbols) {
    if (symbol.line == snapshot.context.enclosingFnLine &&
        symbol.col == snapshot.context.enclosingFnCol) {
      return symbol.endLine;
    }
  }
  return snapshot.context.enclosingFnLine;
}

bool isShadowedLocal(const Parsed& parsed, const Snapshot& snapshot, const Resolved& target) {
  if (target.role != "local" && target.role != "parameter" && target.role != "loop variable") {
    return false;
  }
  const int endLine = enclosingEndLine(snapshot);
  const Snapshot full = snapshotAt(parsed, endLine > 0 ? endLine : snapshot.context.cursorLine);
  int count = 0;
  for (const Item& local : full.context.locals) {
    if (local.label == target.name) ++count;
  }
  return count > 1;
}

std::string hoverText(const Resolved& resolved) {
  if (!resolved.found) return std::string();
  if (resolved.role == "keyword") return "keyword `" + resolved.name + "`";
  if (resolved.role == "builtin") return "builtin `" + resolved.name + "`";
  std::string text;
  if (resolved.kind == Function || resolved.kind == Method || resolved.kind == Class ||
      resolved.kind == Struct || resolved.kind == Enum || resolved.kind == Interface ||
      resolved.kind == Module) {
    text = resolved.detail;
  } else if (resolved.kind == Field) {
    text = "field " + resolved.name;
    if (!resolved.detail.empty()) text += ": " + resolved.detail;
  } else if (resolved.kind == EnumMember) {
    text = "enum member " + resolved.name;
    if (!resolved.detail.empty()) text += " " + resolved.detail;
  } else if (resolved.kind == Variable || resolved.kind == Constant) {
    text = resolved.role.empty() ? (resolved.kind == Constant ? "constant " : "variable ")
                                 : resolved.role + " ";
    text += resolved.name;
    if (!resolved.detail.empty() && resolved.detail != resolved.role) {
      text += ": " + resolved.detail;
    }
  } else {
    text = resolved.detail.empty() ? resolved.name : resolved.detail;
  }
  if (text.empty()) text = resolved.name;
  return "```oskel\n" + text + "\n```";
}

bool isIdentifierName(const std::string& name) {
  if (name.empty()) return false;
  const unsigned char first = static_cast<unsigned char>(name[0]);
  if (std::isalpha(first) == 0 && name[0] != '_') return false;
  for (char c : name) {
    if (!isIdentChar(c)) return false;
  }
  return true;
}

bool isKeywordName(const std::string& name) {
  for (const std::string& keyword : keywords()) {
    if (keyword == name) return true;
  }
  return false;
}

bool isBuiltinName(const std::string& name) {
  for (const Item& builtin : builtinItems()) {
    if (builtin.label == name) return true;
  }
  return false;
}

}  // namespace

std::vector<Export> exports(const std::string& source, const std::string& name) {
  std::vector<Export> result;
  const Parsed parsed = parse(source, name);
  if (!parsed.ok) return result;
  Context context;
  std::vector<Symbol> symbols;
  collectTopLevel(*parsed.program, parsed.tokens, context, symbols);
  for (const Symbol& symbol : symbols) {
    if (symbol.kind == Module || isPrivateName(symbol.label)) continue;
    Export entry;
    entry.name = symbol.label;
    entry.detail = symbol.detail;
    entry.kind = symbol.kind;
    entry.line = symbol.nameLine;
    entry.col = symbol.nameCol;
    result.push_back(std::move(entry));
  }
  return result;
}

int symbolKind(int completionKind) {
  switch (completionKind) {
    case Method:
      return 6;
    case Function:
      return 12;
    case Constructor:
      return 9;
    case Field:
      return 8;
    case Variable:
      return 13;
    case Class:
      return 5;
    case Interface:
      return 11;
    case Module:
      return 2;
    case Enum:
      return 10;
    case EnumMember:
      return 22;
    case Constant:
      return 14;
    case Struct:
      return 23;
    default:
      return 13;
  }
}

namespace {

Location outlineRange(const std::string& source, int line, int col, int endLine) {
  Location range;
  const int last = endLine > 0 ? endLine : line;
  range.line = line - 1;
  range.col = col - 1;
  range.endLine = last - 1;
  range.endCol = utf16Length(lineTextAt(source, last - 1));
  range.valid = true;
  return range;
}

DocumentSymbol outlineOf(const std::string& source, const Symbol& symbol) {
  DocumentSymbol out;
  out.name = symbol.label;
  out.detail = symbol.detail;
  out.kind = symbolKind(symbol.kind);
  out.range = outlineRange(source, symbol.line, symbol.col, symbol.endLine);
  out.selectionRange =
      locationOf(symbol.nameLine, symbol.nameCol, static_cast<int>(symbol.label.size()));
  for (const Item& member : symbol.members) {
    if (member.line <= 0) continue;
    DocumentSymbol child;
    child.name = member.label;
    child.detail = member.detail;
    child.kind = symbolKind(member.kind);
    child.range = outlineRange(source, member.line, member.col, member.line);
    child.selectionRange =
        locationOf(member.line, member.col, static_cast<int>(member.label.size()));
    out.children.push_back(std::move(child));
  }
  return out;
}

}  // namespace

std::vector<DocumentSymbol> documentSymbols(const std::string& source, const std::string& name) {
  std::vector<DocumentSymbol> result;
  const Parsed parsed = parse(source, name);
  if (!parsed.ok) return result;
  Context context;
  std::vector<Symbol> symbols;
  collectTopLevel(*parsed.program, parsed.tokens, context, symbols, true);
  for (const Symbol& symbol : symbols) {
    if (symbol.kind == Module) continue;
    result.push_back(outlineOf(source, symbol));
  }
  return result;
}

std::vector<FoldingRange> foldingRanges(const std::string& source, const std::string& name) {
  (void)name;
  std::vector<FoldingRange> result;
  std::vector<Token> tokens;
  try {
    tokens = lex(source);
  } catch (const CompileError&) {
    return result;
  }

  std::vector<int> braces;
  for (const Token& token : tokens) {
    if (token.is(Tok::LBrace)) {
      braces.push_back(token.line);
    } else if (token.is(Tok::RBrace) && !braces.empty()) {
      const int open = braces.back();
      braces.pop_back();
      if (token.line - open >= 2) {
        result.push_back({open - 1, token.line - 2, "region"});
      }
    }
  }

  size_t index = 0;
  while (index < tokens.size()) {
    if (!tokens[index].is(Tok::Import)) {
      ++index;
      continue;
    }
    const int start = tokens[index].line;
    int end = start;
    size_t next = index + 1;
    while (next < tokens.size()) {
      if (tokens[next].is(Tok::Semicolon)) {
        end = tokens[next].line;
        ++next;
        break;
      }
      if (tokens[next].is(Tok::Eof)) break;
      ++next;
    }
    while (next < tokens.size() && tokens[next].is(Tok::Import) && tokens[next].line <= end + 1) {
      index = next;
      ++next;
      while (next < tokens.size()) {
        if (tokens[next].is(Tok::Semicolon)) {
          end = tokens[next].line;
          ++next;
          break;
        }
        if (tokens[next].is(Tok::Eof)) break;
        ++next;
      }
    }
    if (end - start >= 1) {
      result.push_back({start - 1, end - 1, "imports"});
    }
    index = next;
  }
  return result;
}

Hover hover(const std::string& source, const std::string& name, int line, int character) {
  const Resolved resolved = resolveAt(source, name, line, character);
  Hover result;
  if (!resolved.found) return result;
  result.found = true;
  result.contents = hoverText(resolved);
  result.range = resolved.range;
  return result;
}

Location definition(const std::string& source, const std::string& name, int line, int character) {
  const Resolved resolved = resolveAt(source, name, line, character);
  if (!resolved.found || !hasDeclaration(resolved)) return {};
  return locationOf(resolved.declLine, resolved.declCol, static_cast<int>(resolved.name.size()));
}

RenameTarget prepareRename(const std::string& source, const std::string& name, int line,
                           int character) {
  RenameTarget target;
  const Parsed parsed = parse(source, name);
  if (!parsed.ok) return target;
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(parsed.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) return target;
  const Snapshot snapshot = snapshotAt(parsed, token->line);
  const Resolved resolved = resolveToken(parsed, snapshot, *token);
  if (!resolved.found || !resolved.renameable || !hasDeclaration(resolved)) return target;
  if (isShadowedLocal(parsed, snapshot, resolved)) return target;
  target.valid = true;
  target.placeholder = resolved.name;
  target.range = resolved.range;
  return target;
}

RenameResult collectReferences(const std::string& source, const std::string& name, int line,
                               int character, const std::string& action,
                               const std::string& failure) {
  RenameResult result;
  const Parsed parsed = parse(source, name);
  if (!parsed.ok) {
    result.error = "the document does not parse";
    return result;
  }
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(parsed.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) {
    result.error = "there is no symbol at the cursor";
    return result;
  }
  const Snapshot cursorSnapshot = snapshotAt(parsed, token->line);
  const Resolved target = resolveToken(parsed, cursorSnapshot, *token);
  if (!target.found || !target.renameable || !hasDeclaration(target)) {
    result.error = failure;
    return result;
  }
  if (isShadowedLocal(parsed, cursorSnapshot, target)) {
    result.error = "cannot " + action + ": '" + target.name + "' is shadowed in this scope";
    return result;
  }

  std::map<int, Snapshot> snapshots;
  auto snapshotFor = [&](int lineNumber) -> const Snapshot& {
    auto found = snapshots.find(lineNumber);
    if (found == snapshots.end()) {
      found = snapshots.emplace(lineNumber, snapshotAt(parsed, lineNumber)).first;
    }
    return found->second;
  };

  if (target.kind == Field || target.kind == Method || target.kind == EnumMember) {
    for (const Token& candidate : parsed.tokens) {
      if (candidate.type != Tok::Ident || candidate.lexeme != target.name) continue;
      const Token* previous = previousToken(parsed.tokens, &candidate);
      if (previous == nullptr ||
          (previous->type != Tok::Dot && previous->type != Tok::QuestionDot)) {
        continue;
      }
      const Token* receiver = previousToken(parsed.tokens, previous);
      if (receiver == nullptr || receiver->type != Tok::Ident) {
        result.error = "cannot " + action + ": the receiver type is not known";
        return result;
      }
      const std::string type = typeOfName(snapshotFor(candidate.line), receiver->lexeme);
      if (type.empty() || baseType(type) == "any") {
        result.error = "cannot " + action + ": the type of '" + receiver->lexeme + "' is unknown";
        return result;
      }
    }
  }

  std::set<std::pair<int, int>> seen;
  for (const Token& candidate : parsed.tokens) {
    if (candidate.type != Tok::Ident || candidate.lexeme != target.name) continue;
    const Resolved resolved = resolveToken(parsed, snapshotFor(candidate.line), candidate);
    if (!resolved.found || resolved.name != target.name || resolved.kind != target.kind) {
      continue;
    }
    if (resolved.declLine != target.declLine || resolved.declCol != target.declCol) continue;
    if (!seen.insert({candidate.line, candidate.col}).second) continue;
    result.locations.push_back(tokenLocation(candidate));
  }
  if (result.locations.empty()) {
    result.error = failure;
    return result;
  }
  result.valid = true;
  return result;
}

RenameResult references(const std::string& source, const std::string& name, int line,
                        int character) {
  return collectReferences(source, name, line, character, "reference",
                           "this symbol cannot be referenced");
}

bool isWriteOperator(Tok type) {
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
    case Tok::PlusPlus:
    case Tok::MinusMinus:
      return true;
    default:
      return false;
  }
}

std::vector<DocumentHighlight> documentHighlights(const std::string& source,
                                                  const std::string& name, int line,
                                                  int character) {
  std::vector<DocumentHighlight> result;
  const RenameResult referencesResult = references(source, name, line, character);
  if (!referencesResult.valid) return result;
  const Parsed parsed = parse(source, name);
  const Location declaration = definition(source, name, line, character);
  for (const Location& location : referencesResult.locations) {
    DocumentHighlight highlight;
    highlight.range = location;
    highlight.kind = 2;
    if (declaration.valid && location.line == declaration.line && location.col == declaration.col) {
      highlight.kind = 3;
    } else if (parsed.ok) {
      const Token* token = tokenAt(parsed.tokens, location.line + 1, location.col + 1);
      if (token != nullptr) {
        const size_t index = static_cast<size_t>(token - parsed.tokens.data());
        if (index + 1 < parsed.tokens.size() && isWriteOperator(parsed.tokens[index + 1].type)) {
          highlight.kind = 3;
        }
      }
    }
    result.push_back(std::move(highlight));
  }
  return result;
}

RenameResult rename(const std::string& source, const std::string& name, int line, int character,
                    const std::string& newName) {
  if (!isIdentifierName(newName)) {
    RenameResult result;
    result.error = "the new name is not a valid identifier";
    return result;
  }
  if (isKeywordName(newName)) {
    RenameResult result;
    result.error = "cannot rename to the keyword '" + newName + "'";
    return result;
  }
  if (isBuiltinName(newName)) {
    RenameResult result;
    result.error = "cannot rename to the builtin '" + newName + "'";
    return result;
  }
  if (isPrivateName(newName)) {
    RenameResult result;
    result.error = "cannot rename to a compiler-private name";
    return result;
  }
  return collectReferences(source, name, line, character, "rename",
                           "this symbol cannot be renamed");
}
int openCallBefore(const std::vector<Token>& tokens, int line, int col) {
  int depth = 0;
  for (int index = static_cast<int>(tokens.size()) - 1; index >= 0; --index) {
    const Token& token = tokens[static_cast<size_t>(index)];
    if (token.line > line || (token.line == line && token.col >= col)) continue;
    if (token.type == Tok::RParen) {
      ++depth;
      continue;
    }
    if (token.type == Tok::LParen) {
      if (depth == 0) return index;
      --depth;
    }
  }
  return -1;
}

int calleeIndexBefore(const std::vector<Token>& tokens, int openIndex) {
  int index = openIndex - 1;
  if (index < 0 || tokens[static_cast<size_t>(index)].type != Tok::Gt) return index;
  int depth = 1;
  for (--index; index >= 0; --index) {
    const Tok type = tokens[static_cast<size_t>(index)].type;
    if (type == Tok::Gt) {
      ++depth;
    } else if (type == Tok::Lt) {
      --depth;
      if (depth == 0) return index - 1;
    }
  }
  return openIndex - 1;
}

bool isDeclarationParenthesis(const std::vector<Token>& tokens, int calleeIndex) {
  if (calleeIndex <= 0) return false;
  const Tok previous = tokens[static_cast<size_t>(calleeIndex - 1)].type;
  return previous == Tok::Fn || previous == Tok::Class || previous == Tok::Struct ||
         previous == Tok::Enum || previous == Tok::Interface || previous == Tok::Trait ||
         previous == Tok::If || previous == Tok::While || previous == Tok::For ||
         previous == Tok::Switch || previous == Tok::Catch;
}

std::string joinParameters(const std::vector<std::string>& parameters) {
  std::string out;
  for (const std::string& parameter : parameters) {
    if (!out.empty()) out += ", ";
    out += parameter;
  }
  return out;
}

SignatureHelp signatureHelp(const std::string& source, const std::string& name, int line,
                            int character) {
  SignatureHelp result;
  const Parsed parsed = parse(source, name);
  if (!parsed.ok) return result;

  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const int cursorLine = line + 1;
  const int cursorCol = byteColumn + 1;
  const int openIndex = openCallBefore(parsed.tokens, cursorLine, cursorCol);
  if (openIndex < 0) return result;
  const int calleeIndex = calleeIndexBefore(parsed.tokens, openIndex);
  if (calleeIndex < 0) return result;
  const Token& callee = parsed.tokens[static_cast<size_t>(calleeIndex)];
  if (callee.type != Tok::Ident || isDeclarationParenthesis(parsed.tokens, calleeIndex)) {
    return result;
  }

  const Token* before =
      calleeIndex > 0 ? &parsed.tokens[static_cast<size_t>(calleeIndex - 1)] : nullptr;
  const bool memberCall =
      before != nullptr && (before->type == Tok::Dot || before->type == Tok::QuestionDot);
  std::string label;
  std::vector<std::string> parameters;
  const Snapshot snapshot = snapshotAt(parsed, cursorLine);

  if (memberCall) {
    const Token* receiver =
        calleeIndex >= 2 ? &parsed.tokens[static_cast<size_t>(calleeIndex - 2)] : nullptr;
    std::string receiverType;
    if (receiver != nullptr && receiver->type == Tok::Ident) {
      receiverType = typeOfName(snapshot, receiver->lexeme);
    } else if (receiver != nullptr && receiver->type == Tok::Str) {
      receiverType = "string";
    }
    if (!receiverType.empty()) {
      const auto types = typeIndex(snapshot.symbols);
      for (const Item& member : membersOf(receiverType, types)) {
        if (member.label != callee.lexeme || member.detail == "builtin method") continue;
        label = member.detail;
        parameters = member.parameters;
        break;
      }
    }
  } else {
    for (const Symbol& symbol : snapshot.symbols) {
      if (symbol.label != callee.lexeme) continue;
      if (symbol.kind != Function && symbol.kind != Class) continue;
      label = symbol.kind == Class ? symbol.label + "(" + joinParameters(symbol.parameters) + ")"
                                   : symbol.detail;
      parameters = symbol.parameters;
      break;
    }
  }
  if (label.empty()) return result;

  int activeParameter = 0;
  int depth = 0;
  for (int index = openIndex + 1; index < static_cast<int>(parsed.tokens.size()); ++index) {
    const Token& token = parsed.tokens[static_cast<size_t>(index)];
    if (token.line > cursorLine || (token.line == cursorLine && token.col >= cursorCol)) break;
    if (token.type == Tok::LParen || token.type == Tok::LBracket || token.type == Tok::LBrace) {
      ++depth;
    } else if (token.type == Tok::RParen || token.type == Tok::RBracket ||
               token.type == Tok::RBrace) {
      if (depth == 0) break;
      --depth;
    } else if (token.type == Tok::Comma && depth == 0) {
      ++activeParameter;
    }
  }
  if (parameters.empty()) {
    activeParameter = 0;
  } else if (activeParameter >= static_cast<int>(parameters.size())) {
    activeParameter = static_cast<int>(parameters.size()) - 1;
  }

  Signature signature;
  signature.label = label;
  for (const std::string& parameter : parameters) {
    signature.parameters.push_back({parameter});
  }
  result.valid = true;
  result.signatures.push_back(std::move(signature));
  result.activeSignature = 0;
  result.activeParameter = activeParameter;
  return result;
}
}  // namespace lsp_completion
