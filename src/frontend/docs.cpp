#include "frontend/docs.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

std::string jsonEscape(const std::string& text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (const unsigned char c : text) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buffer[7];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(c));
          out += buffer;
        } else {
          out += static_cast<char>(c);
        }
        break;
    }
  }
  return out;
}

void addString(std::string& out, const char* name, const std::string& value) {
  out += '"';
  out += name;
  out += "\": \"";
  out += jsonEscape(value);
  out += '"';
}

void addNumber(std::string& out, const char* name, long long value) {
  out += '"';
  out += name;
  out += "\": ";
  out += std::to_string(value);
}

void addBool(std::string& out, const char* name, bool value) {
  out += '"';
  out += name;
  out += "\": ";
  out += value ? "true" : "false";
}

void addStringArray(std::string& out, const char* name, const std::vector<std::string>& values) {
  out += '"';
  out += name;
  out += "\": [";
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0) out += ',';
    out += '"';
    out += jsonEscape(values[i]);
    out += '"';
  }
  out += ']';
}

// The annotation as the user wrote it: a union, a callback, a generic
// instantiation or a nullable type all render back to source-like text.
std::string typeText(const TypeRef& type) {
  if (!type.isPresent()) return "";
  std::string text;
  if (type.isCallback()) {
    text = "fn(";
    for (std::size_t i = 0; i < type.callbackParams.size(); ++i) {
      if (i != 0) text += ", ";
      text += type.callbackParams[i];
    }
    text += "): ";
    text += type.callbackReturn.empty() ? "void" : type.callbackReturn;
  } else {
    text = type.name;
    if (type.isGeneric()) {
      text += '<';
      for (std::size_t i = 0; i < type.typeArgs.size(); ++i) {
        if (i != 0) text += ", ";
        text += typeText(type.typeArgs[i]);
      }
      text += '>';
    }
    for (const std::string& alternative : type.alternatives) {
      text += " | ";
      text += alternative;
    }
  }
  if (type.nullable) text += '?';
  return text;
}

std::string paramsJson(const std::vector<Param>& params) {
  std::string out = "[";
  for (std::size_t i = 0; i < params.size(); ++i) {
    if (i != 0) out += ',';
    out += '{';
    addString(out, "name", params[i].name);
    out += ',';
    addString(out, "type", typeText(params[i].type));
    out += ',';
    addBool(out, "variadic", params[i].variadic);
    out += '}';
  }
  out += ']';
  return out;
}

std::string fieldsJson(const std::vector<StructField>& fields) {
  std::string out = "[";
  for (std::size_t i = 0; i < fields.size(); ++i) {
    if (i != 0) out += ',';
    out += '{';
    addString(out, "name", fields[i].name);
    out += ',';
    addString(out, "type", typeText(fields[i].type));
    out += ',';
    addString(out, "doc", fields[i].doc.text);
    out += ',';
    addNumber(out, "line", fields[i].line);
    out += ',';
    addNumber(out, "col", fields[i].col);
    out += '}';
  }
  out += ']';
  return out;
}

using ClassMap = std::unordered_map<std::string, const ClassInfo*>;

std::string inheritedDoc(const ClassMethodInfo& method, const ClassInfo& info,
                         const std::unordered_map<std::string, Parser::InterfaceInfo>& interfaces,
                         const ClassMap& classes) {
  if (!method.doc.text.empty()) return method.doc.text;
  for (const std::string& name : info.interfaces) {
    auto it = interfaces.find(name);
    if (it == interfaces.end()) continue;
    auto methodIt = it->second.methods.find(method.name);
    if (methodIt != it->second.methods.end() && !methodIt->second.doc.text.empty()) {
      return methodIt->second.doc.text;
    }
  }
  for (const std::string& name : info.ancestors) {
    auto it = classes.find(name);
    if (it == classes.end()) continue;
    for (const ClassMethodInfo& base : it->second->methods) {
      if (base.name == method.name && !base.doc.text.empty()) return base.doc.text;
    }
  }
  return {};
}

std::string methodsJson(const std::vector<ClassMethodInfo>& methods, const ClassInfo& info,
                        const std::unordered_map<std::string, Parser::InterfaceInfo>& interfaces,
                        const ClassMap& classes) {
  std::string out = "[";
  for (std::size_t i = 0; i < methods.size(); ++i) {
    if (i != 0) out += ',';
    const ClassMethodInfo& method = methods[i];
    out += '{';
    addString(out, "name", method.name);
    out += ',';
    addString(out, "doc", inheritedDoc(method, info, interfaces, classes));
    out += ',';
    out += "\"params\": ";
    out += paramsJson(method.params);
    out += ',';
    addString(out, "returnType", typeText(method.returnType));
    out += ',';
    addBool(out, "async", method.isAsync);
    out += ',';
    addNumber(out, "line", method.line);
    out += ',';
    addNumber(out, "col", method.col);
    out += '}';
  }
  out += ']';
  return out;
}

// The modifiers a function declaration carries, shared by the documentation
// model and the annotations model so the two cannot drift.
std::vector<std::string> fnModifiers(const FnDeclStmt& fn) {
  std::vector<std::string> modifiers;
  if (fn.isNative) modifiers.emplace_back("native");
  if (fn.isAsm) modifiers.emplace_back("asm");
  if (fn.isExport) modifiers.emplace_back("export");
  if (fn.isAsync) modifiers.emplace_back("async");
  if (fn.isTest) modifiers.emplace_back("test");
  if (fn.mustUse) modifiers.emplace_back("mustUse");
  if (fn.deprecation.present) {
    modifiers.emplace_back("deprecated");
    // Java's `forRemoval`: a tool can tell a deprecation that will disappear
    // from one that merely points at a replacement.
    if (fn.deprecation.forRemoval) modifiers.emplace_back("deprecatedForRemoval");
  }
  return modifiers;
}

std::string functionJson(const FnDeclStmt& fn, int line, int col) {
  std::string out = "{";
  addString(out, "kind", "function");
  out += ',';
  addString(out, "name", fn.name);
  out += ',';
  addString(out, "doc", fn.doc.text);
  out += ',';
  out += "\"params\": ";
  out += paramsJson(fn.params);
  out += ',';
  addString(out, "returnType", typeText(fn.returnType));
  out += ',';
  addStringArray(out, "modifiers", fnModifiers(fn));
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string classJson(const FnDeclStmt& ctor, int line, int col,
                      const std::unordered_map<std::string, Parser::InterfaceInfo>& interfaces,
                      const ClassMap& classes) {
  const ClassInfo& info = *ctor.classInfo;
  std::string out = "{";
  addString(out, "kind", "class");
  out += ',';
  addString(out, "name", info.name);
  out += ',';
  addString(out, "doc", info.doc.text);
  out += ',';
  addString(out, "extends", info.parent);
  out += ',';
  addStringArray(out, "implements", info.interfaces);
  out += ',';
  out += "\"fields\": ";
  out += fieldsJson(info.fields);
  out += ',';
  out += "\"methods\": ";
  out += methodsJson(info.methods, info, interfaces, classes);
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string structJson(const StructDeclStmt& decl, int line, int col) {
  std::string out = "{";
  addString(out, "kind", "struct");
  out += ',';
  addString(out, "name", decl.name);
  out += ',';
  addString(out, "doc", decl.doc.text);
  out += ',';
  addStringArray(out, "typeParams", decl.typeParams);
  out += ',';
  out += "\"fields\": ";
  out += fieldsJson(decl.fields);
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string enumJson(const EnumDeclStmt& decl, int line, int col) {
  std::string out = "{";
  addString(out, "kind", "enum");
  out += ',';
  addString(out, "name", decl.name);
  out += ',';
  addString(out, "doc", decl.doc.text);
  out += ',';
  out += "\"members\": [";
  for (std::size_t i = 0; i < decl.members.size(); ++i) {
    if (i != 0) out += ',';
    const EnumMember& member = decl.members[i];
    out += '{';
    addString(out, "name", member.name);
    out += ',';
    addNumber(out, "value", static_cast<long long>(member.value));
    out += ',';
    addString(out, "doc", member.doc.text);
    out += ',';
    addNumber(out, "line", member.line);
    out += ',';
    addNumber(out, "col", member.col);
    out += '}';
  }
  out += ']';
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string annotationJson(const AnnotationDeclStmt& decl, int line, int col) {
  std::string out = "{";
  addString(out, "kind", "annotation");
  out += ',';
  addString(out, "name", decl.name);
  out += ',';
  addString(out, "doc", decl.doc.text);
  out += ',';
  out += "\"fields\": ";
  out += fieldsJson(decl.fields);
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string variableJson(const LetStmt& decl, int line, int col) {
  std::string out = "{";
  addString(out, "kind", "variable");
  out += ',';
  addString(out, "name", decl.name);
  out += ',';
  addString(out, "doc", decl.doc.text);
  out += ',';
  addString(out, "type", typeText(decl.type));
  out += ',';
  addString(out, "binding",
            decl.kind == Tok::Const ? "const"
            : decl.kind == Tok::Let ? "let"
                                    : "var");
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string importJson(const ImportStmt& decl, int line, int col) {
  std::string out = "{";
  addString(out, "kind", "import");
  out += ',';
  addString(out, "module", decl.module);
  out += ',';
  const char* mode = "qualified";
  if (decl.mode == ImportStmt::Mode::Wildcard) mode = "wildcard";
  if (decl.mode == ImportStmt::Mode::Selective) mode = "selective";
  addString(out, "mode", mode);
  out += ',';
  addString(out, "alias", decl.alias);
  out += ',';
  addStringArray(out, "names", decl.names);
  out += ',';
  addString(out, "doc", decl.doc.text);
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string externJson(const ExternBlockStmt& block, int line, int col) {
  std::string out = "{";
  addString(out, "kind", "extern");
  out += ',';
  addString(out, "abi", block.abi);
  out += ',';
  addString(out, "doc", block.doc.text);
  out += ',';
  out += "\"functions\": [";
  for (std::size_t i = 0; i < block.decls.size(); ++i) {
    if (i != 0) out += ',';
    const FnDeclStmt& fn = block.decls[i];
    out += '{';
    addString(out, "name", fn.name);
    out += ',';
    addString(out, "doc", fn.doc.text);
    out += ',';
    out += "\"params\": ";
    out += paramsJson(fn.params);
    out += ',';
    addString(out, "returnType", typeText(fn.returnType));
    out += ',';
    addBool(out, "variadic", fn.cVariadic);
    out += '}';
  }
  out += ']';
  out += ',';
  addNumber(out, "line", line);
  out += ',';
  addNumber(out, "col", col);
  out += '}';
  return out;
}

std::string interfaceJson(const Parser::InterfaceInfo& info) {
  std::vector<const Parser::InterfaceMethodInfo*> methods;
  methods.reserve(info.methods.size());
  for (const auto& entry : info.methods) methods.push_back(&entry.second);
  std::sort(methods.begin(), methods.end(),
            [](const Parser::InterfaceMethodInfo* a, const Parser::InterfaceMethodInfo* b) {
              return a->line < b->line || (a->line == b->line && a->col < b->col);
            });
  std::string out = "{";
  addString(out, "kind", "interface");
  out += ',';
  addString(out, "name", info.name);
  out += ',';
  addString(out, "doc", info.doc.text);
  out += ',';
  out += "\"methods\":[";
  for (std::size_t i = 0; i < methods.size(); ++i) {
    if (i != 0) out += ',';
    const Parser::InterfaceMethodInfo& method = *methods[i];
    out += '{';
    addString(out, "name", method.name);
    out += ',';
    addString(out, "doc", method.doc.text);
    out += ',';
    out += "\"params\": ";
    out += paramsJson(method.params);
    out += ',';
    addString(out, "returnType", typeText(method.returnType));
    out += ',';
    addBool(out, "async", method.isAsync);
    out += ',';
    addNumber(out, "line", method.line);
    out += ',';
    addNumber(out, "col", method.col);
    out += '}';
  }
  out += ']';
  out += ',';
  addNumber(out, "line", info.line);
  out += ',';
  addNumber(out, "col", info.col);
  out += '}';
  return out;
}

// A folded annotation value as the two fields the models share:
// `"type": "string", "value": "/users"`. An integer is exact; a finite float
// or double reuses the VM's shortest round-trip text, so the JSON reads back as
// the same value. A non-finite double has no JSON number, so it travels as its
// text ("inf", "-inf", "nan") while `type` still says `double`.
void addAnnotationValue(std::string& out, const Value& value) {
  addString(out, "type", value.isNil() ? "nil" : value.typeName());
  out += ',';
  out += "\"value\": ";
  if (value.isNil()) {
    out += "null";
  } else if (value.isBool()) {
    out += value.asBool() ? "true" : "false";
  } else if (value.isInt()) {
    out += std::to_string(value.asInt());
  } else if (value.isNumber()) {
    const std::string text = value.toString();
    if (text == "inf" || text == "-inf" || text == "nan") {
      out += '"';
      out += text;
      out += '"';
    } else {
      out += text;
    }
  } else if (value.isStr()) {
    out += '"';
    out += jsonEscape(value.asStr());
    out += '"';
  } else {
    out += "null";  // unreachable: an annotation value is a constant
  }
}

std::string annotationValueJson(const Value& value) {
  std::string out = "{";
  addAnnotationValue(out, value);
  out += '}';
  return out;
}

std::string annotationFieldsJson(const std::vector<StructField>& fields, const Parser& parser) {
  std::string out = "[";
  for (std::size_t i = 0; i < fields.size(); ++i) {
    if (i != 0) out += ',';
    const StructField& field = fields[i];
    out += '{';
    addString(out, "name", field.name);
    out += ',';
    addString(out, "type", typeText(field.type));
    out += ',';
    out += "\"default\": ";
    Value value;
    const bool hasDefault =
        field.initializer && parser.foldAnnotationConstant(*field.initializer, value);
    out += hasDefault ? annotationValueJson(value) : std::string("null");
    out += ',';
    addString(out, "doc", field.doc.text);
    out += ',';
    addNumber(out, "line", field.line);
    out += ',';
    addNumber(out, "col", field.col);
    out += '}';
  }
  out += ']';
  return out;
}

std::string annotationArgumentsJson(const std::vector<AnnotationArgument>& arguments,
                                    const Parser& parser) {
  std::string out = "[";
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    if (i != 0) out += ',';
    const AnnotationArgument& argument = arguments[i];
    out += '{';
    addString(out, "name", argument.name);
    out += ',';
    Value value;
    if (parser.foldAnnotationConstant(*argument.value, value)) {
      addAnnotationValue(out, value);
    } else {
      addString(out, "type", "unknown");
      out += ',';
      out += "\"value\": null";
    }
    out += ',';
    addNumber(out, "line", argument.line);
    out += ',';
    addNumber(out, "col", argument.col);
    out += '}';
  }
  out += ']';
  return out;
}

std::string annotationUseJson(const AnnotationUse& use, const std::string& targetKind,
                              const std::string& targetName,
                              const std::vector<std::string>& targetModifiers, int targetLine,
                              int targetCol, const Parser& parser) {
  std::string out = "{";
  addString(out, "annotation", use.name);
  out += ',';
  // The module that declares the annotation, empty for a local declaration.
  // A processor uses it to find the fields of an imported annotation.
  addString(out, "module", use.module);
  out += ',';
  out += "\"target\": {";
  addString(out, "kind", targetKind);
  out += ',';
  addString(out, "name", targetName);
  out += ',';
  addStringArray(out, "modifiers", targetModifiers);
  out += ',';
  addNumber(out, "line", targetLine);
  out += ',';
  addNumber(out, "col", targetCol);
  out += '}';
  out += ',';
  out += "\"arguments\": ";
  out += annotationArgumentsJson(use.arguments, parser);
  out += ',';
  addNumber(out, "line", use.line);
  out += ',';
  addNumber(out, "col", use.col);
  out += '}';
  return out;
}

}  // namespace

std::string docsJson(const std::string& path, const Stmt& program,
                     const std::unordered_map<std::string, Parser::InterfaceInfo>& interfaces,
                     const DocComment& moduleDoc) {
  struct Entry {
    int line = 0;
    int col = 0;
    std::string json;
  };
  std::vector<Entry> entries;
  std::string moduleDocText = moduleDoc.text;
  int moduleDocLine = moduleDocText.empty() ? 0 : moduleDoc.line;
  const auto* block = std::get_if<BlockStmt>(&program.node);
  ClassMap classes;
  if (block != nullptr) {
    for (const StmtPtr& child : block->stmts) {
      if (!child) continue;
      const auto* fn = std::get_if<FnDeclStmt>(&child->node);
      if (fn != nullptr && fn->isClassConstructor && fn->classInfo) {
        classes[fn->classInfo->name] = &*fn->classInfo;
      }
    }
    for (const StmtPtr& child : block->stmts) {
      if (!child) continue;
      if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        // A class is expanded into two hidden builders plus the constructor;
        // the builders are not declarations a user wrote.
        if (fn->name.rfind("$class$", 0) == 0) continue;
        if (fn->isClassConstructor && fn->classInfo) {
          entries.push_back(
              {child->line, child->col,
               classJson(*fn, child->line, child->col, interfaces, classes)});
        } else {
          entries.push_back({child->line, child->col, functionJson(*fn, child->line, child->col)});
        }
      } else if (const auto* decl = std::get_if<StructDeclStmt>(&child->node)) {
        entries.push_back({child->line, child->col, structJson(*decl, child->line, child->col)});
      } else if (const auto* decl = std::get_if<EnumDeclStmt>(&child->node)) {
        entries.push_back({child->line, child->col, enumJson(*decl, child->line, child->col)});
      } else if (const auto* decl = std::get_if<AnnotationDeclStmt>(&child->node)) {
        entries.push_back(
            {child->line, child->col, annotationJson(*decl, child->line, child->col)});
      } else if (const auto* decl = std::get_if<LetStmt>(&child->node)) {
        entries.push_back({child->line, child->col, variableJson(*decl, child->line, child->col)});
      } else if (const auto* decl = std::get_if<ImportStmt>(&child->node)) {
        // The doc comment before the first `import` documents the module. A
        // top-level `const` is hoisted to the front of the program, so source
        // order comes from the line, not from the statement position.
        if (moduleDocLine == 0 || child->line < moduleDocLine) {
          moduleDocLine = child->line;
          moduleDocText = decl->doc.text;
        }
        entries.push_back({child->line, child->col, importJson(*decl, child->line, child->col)});
      } else if (const auto* decl = std::get_if<ExternBlockStmt>(&child->node)) {
        entries.push_back({child->line, child->col, externJson(*decl, child->line, child->col)});
      }
    }
  }
  // An interface erases to an empty block, so it comes from the parser table
  // instead of the statement list. Sorting by line keeps the source order.
  std::vector<const Parser::InterfaceInfo*> interfaceList;
  interfaceList.reserve(interfaces.size());
  for (const auto& entry : interfaces) interfaceList.push_back(&entry.second);
  std::sort(interfaceList.begin(), interfaceList.end(),
            [](const Parser::InterfaceInfo* a, const Parser::InterfaceInfo* b) {
              return a->line < b->line || (a->line == b->line && a->col < b->col);
            });
  for (const Parser::InterfaceInfo* info : interfaceList) {
    entries.push_back({info->line, info->col, interfaceJson(*info)});
  }
  std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    return a.line < b.line || (a.line == b.line && a.col < b.col);
  });

  std::string out = "{\n  \"formatVersion\": 1,\n  ";
  addString(out, "path", path);
  out += ",\n  ";
  addString(out, "moduleDoc", moduleDocText);
  out += ",\n  \"declarations\": [";
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (i != 0) out += ',';
    out += "\n    ";
    out += entries[i].json;
  }
  if (!entries.empty()) out += "\n  ";
  out += "]\n}\n";
  return out;
}

std::string annotationsJson(const std::string& path, const Stmt& program, const Parser& parser) {
  struct Entry {
    int line = 0;
    int col = 0;
    std::string json;
  };
  std::vector<Entry> annotations;
  std::vector<Entry> uses;
  const auto* block = std::get_if<BlockStmt>(&program.node);
  if (block != nullptr) {
    for (const StmtPtr& child : block->stmts) {
      if (!child) continue;
      if (const auto* decl = std::get_if<AnnotationDeclStmt>(&child->node)) {
        std::string json = "{";
        addString(json, "name", decl->name);
        json += ',';
        addString(json, "doc", decl->doc.text);
        json += ',';
        json += "\"fields\": ";
        json += annotationFieldsJson(decl->fields, parser);
        json += ',';
        addNumber(json, "line", child->line);
        json += ',';
        addNumber(json, "col", child->col);
        json += '}';
        annotations.push_back({child->line, child->col, json});
        continue;
      }
      const char* kind = nullptr;
      std::string name;
      std::vector<std::string> modifiers;
      const std::vector<AnnotationUse>* used = nullptr;
      if (const auto* fn = std::get_if<FnDeclStmt>(&child->node)) {
        // A class expands into two hidden builders plus its constructor; the
        // builders are not declarations a user wrote.
        if (fn->name.rfind("$class$", 0) == 0) continue;
        kind = "function";
        name = fn->name;
        if (fn->isClassConstructor && fn->classInfo) {
          kind = "class";
          name = fn->classInfo->name;
        }
        modifiers = fnModifiers(*fn);
        used = &fn->annotations;
      } else if (const auto* decl = std::get_if<StructDeclStmt>(&child->node)) {
        kind = "struct";
        name = decl->name;
        used = &decl->annotations;
      } else if (const auto* decl = std::get_if<EnumDeclStmt>(&child->node)) {
        kind = "enum";
        name = decl->name;
        used = &decl->annotations;
      }
      if (kind == nullptr || used == nullptr) continue;
      for (const AnnotationUse& use : *used) {
        uses.push_back(
            {use.line, use.col,
             annotationUseJson(use, kind, name, modifiers, child->line, child->col, parser)});
      }
    }
  }
  const auto bySource = [](const Entry& a, const Entry& b) {
    return a.line < b.line || (a.line == b.line && a.col < b.col);
  };
  std::stable_sort(annotations.begin(), annotations.end(), bySource);
  std::stable_sort(uses.begin(), uses.end(), bySource);

  std::string out = "{\n  \"formatVersion\": 1,\n  ";
  addString(out, "path", path);
  out += ",\n  \"annotations\": [";
  for (std::size_t i = 0; i < annotations.size(); ++i) {
    if (i != 0) out += ',';
    out += "\n    ";
    out += annotations[i].json;
  }
  if (!annotations.empty()) out += "\n  ";
  out += "],\n  \"uses\": [";
  for (std::size_t i = 0; i < uses.size(); ++i) {
    if (i != 0) out += ',';
    out += "\n    ";
    out += uses[i].json;
  }
  if (!uses.empty()) out += "\n  ";
  out += "]\n}\n";
  return out;
}
