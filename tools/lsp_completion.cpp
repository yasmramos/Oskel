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

std::string typeSpelling(const TypeRef& type) {
  if (type.name.empty()) return std::string();
  std::string out = type.name;
  for (const std::string& alternative : type.alternatives) out += " | " + alternative;
  if (type.nullable) out += '?';
  return out;
}

std::string parameterList(const std::vector<Param>& params) {
  std::string out = "(";
  for (size_t index = 0; index < params.size(); ++index) {
    if (index > 0) out += ", ";
    out += params[index].name;
    const std::string type = typeSpelling(params[index].type);
    if (!type.empty()) out += ": " + type;
    if (params[index].variadic) out += "...";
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

struct Symbol {
  std::string label;
  std::string detail;
  int kind = Text;
  std::vector<Item> members;
  int line = 1;
  int endLine = 1;
};

struct Context {
  int cursorLine = 1;
  const FnDeclStmt* enclosingFn = nullptr;
  int enclosingSpan = INT_MAX;
  int enclosingClass = -1;
  std::vector<Item> locals;
  std::map<std::string, std::string> types;
};

void addLocal(Context& context, const std::string& name, const std::string& type,
              const char* fallback) {
  if (name.empty()) return;
  Item item;
  item.label = name;
  item.detail = type.empty() ? fallback : type;
  item.kind = Variable;
  context.locals.push_back(std::move(item));
  if (!type.empty()) context.types[name] = type;
}

void addFields(const std::vector<StructField>& fields, std::vector<Item>& members) {
  for (const StructField& field : fields) {
    Item item;
    item.label = field.name;
    item.detail = typeSpelling(field.type);
    item.kind = Field;
    members.push_back(std::move(item));
  }
}

void addClassMethods(const std::vector<ClassMethodSig>& methods, std::vector<Item>& members) {
  for (const ClassMethodSig& method : methods) {
    Item item;
    item.label = method.name;
    item.detail = methodSignature(method);
    item.kind = Method;
    members.push_back(std::move(item));
  }
}

void addClassInfoMethods(const std::vector<ClassMethodInfo>& methods, std::vector<Item>& members) {
  for (const ClassMethodInfo& method : methods) {
    Item item;
    item.label = method.name;
    item.detail = methodSignature(method);
    item.kind = Method;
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
                     std::vector<Symbol>& symbols) {
  const auto* block = std::get_if<BlockStmt>(&program.node);
  if (block == nullptr) return;

  for (const StmtPtr& child : block->stmts) {
    if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
      if (!fn->isClassConstructor && isPrivateName(fn->name)) continue;
      Symbol symbol;
      symbol.line = child->line;
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      if (fn->isClassConstructor) {
        symbol.label = fn->classInfo != nullptr ? fn->classInfo->name : fn->name;
        symbol.detail = "class " + symbol.label;
        symbol.kind = Class;
        if (fn->classInfo != nullptr) {
          addFields(fn->classInfo->fields, symbol.members);
          addClassInfoMethods(fn->classInfo->methods, symbol.members);
        } else {
          addFields(fn->classFields, symbol.members);
          addClassMethods(fn->classMethods, symbol.members);
        }
      } else {
        symbol.label = fn->name;
        symbol.detail = fn->isAsm ? "asm " + functionSignature(*fn)
                                  : (fn->isNative ? "extern " + functionSignature(*fn)
                                                  : functionSignature(*fn));
        symbol.kind = Function;
      }
      const size_t index = symbols.size();
      symbols.push_back(std::move(symbol));
      if (context.cursorLine >= child->line && context.cursorLine <= symbols.back().endLine) {
        const int span = symbols.back().endLine - child->line;
        if (span < context.enclosingSpan) {
          context.enclosingSpan = span;
          context.enclosingFn = fn;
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
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      addFields(structure->fields, symbol.members);
      symbols.push_back(std::move(symbol));
      continue;
    }

    if (const auto* enumeration = std::get_if<EnumDeclStmt>(&child->node)) {
      Symbol symbol;
      symbol.label = enumeration->name;
      symbol.detail = "enum " + enumeration->name;
      symbol.kind = Enum;
      symbol.line = child->line;
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      for (const ::EnumMember& member : enumeration->members) {
        Item item;
        item.label = member.name;
        item.detail = "= " + std::to_string(member.value);
        item.kind = EnumMember;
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
      symbol.endLine = braceEndLine(tokens, child->line, child->col);
      addFields(annotation->fields, symbol.members);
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
        symbol.line = child->line;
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
        symbols.push_back(std::move(symbol));
      } else if (import->mode == ImportStmt::Mode::Selective) {
        for (const std::string& name : import->names) {
          Symbol symbol;
          symbol.label = name;
          symbol.detail = "from " + import->module;
          symbol.kind = Module;
          symbol.line = child->line;
          symbols.push_back(std::move(symbol));
        }
      }
    }
  }
}

void collectLocals(const Stmt& stmt, Context& context) {
  std::visit(
      [&](const auto& node) {
        using Node = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, BlockStmt>) {
          for (const StmtPtr& child : node.stmts) collectLocals(*child, context);
        } else if constexpr (std::is_same_v<Node, LetStmt>) {
          if (stmt.line <= context.cursorLine) {
            addLocal(context, node.name, typeSpelling(node.type), "local");
          }
        } else if constexpr (std::is_same_v<Node, FnDeclStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, context);
        } else if constexpr (std::is_same_v<Node, IfStmt>) {
          if (node.thenBranch != nullptr) collectLocals(*node.thenBranch, context);
          if (node.elseBranch != nullptr) collectLocals(*node.elseBranch, context);
        } else if constexpr (std::is_same_v<Node, WhileStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, context);
        } else if constexpr (std::is_same_v<Node, DoWhileStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, context);
        } else if constexpr (std::is_same_v<Node, ForStmt>) {
          if (node.init != nullptr) collectLocals(*node.init, context);
          if (node.body != nullptr) collectLocals(*node.body, context);
        } else if constexpr (std::is_same_v<Node, ForInStmt>) {
          if (stmt.line <= context.cursorLine) {
            addLocal(context, node.var, std::string(), "loop variable");
            addLocal(context, node.valueVar, std::string(), "loop variable");
          }
          if (node.body != nullptr) collectLocals(*node.body, context);
        } else if constexpr (std::is_same_v<Node, SwitchStmt>) {
          for (const SwitchCase& branch : node.cases) {
            if (branch.body != nullptr) collectLocals(*branch.body, context);
          }
          if (node.defaultBody != nullptr) collectLocals(*node.defaultBody, context);
        } else if constexpr (std::is_same_v<Node, DeferStmt>) {
          if (node.body != nullptr) collectLocals(*node.body, context);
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
        addLocal(context, param.name, typeSpelling(param.type), "parameter");
      }
      if (context.enclosingFn->body != nullptr) {
        collectLocals(*context.enclosingFn->body, context);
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
    for (const char* name : {"MustUse", "Test"}) {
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

}  // namespace lsp_completion
