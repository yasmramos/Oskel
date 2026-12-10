#include "lsp_project.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/util.h"
#include "frontend/ast.h"
#include "frontend/lexer.h"
#include "frontend/module_resolver.h"
#include "frontend/parser.h"
#include "platform.h"

namespace lsp_project {
namespace {

struct ParsedFile {
  std::vector<Token> tokens;
  StmtPtr program;
  bool ok = false;
};

ParsedFile parseFile(const std::string& source, const std::string& name) {
  ParsedFile parsed;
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

struct Module {
  std::string path;
  std::string file;
  std::string source;
  ParsedFile parsed;
  std::vector<lsp_completion::Export> exports;
};

enum class BindingKind { Namespace, Selective, Wildcard };

struct Binding {
  std::string name;
  std::string module;
  std::string file;
  BindingKind kind = BindingKind::Namespace;
};

ProjectConfig projectConfig;

struct Project {
  std::string rootFile;
  std::string rootSource;
  ParsedFile root;
  std::unique_ptr<ModuleResolver> resolver;
  std::vector<Binding> bindings;
  std::set<int> importLines;
  std::map<std::string, Module> modules;
};

Module& loadModule(Project& project, const std::string& path) {
  auto found = project.modules.find(path);
  if (found != project.modules.end()) return found->second;
  Module module;
  module.path = path;
  std::string message;
  if (project.resolver != nullptr && project.resolver->resolve(path, module.file, message) &&
      readSourceFile(module.file, module.source)) {
    if (std::filesystem::path(module.file).is_relative()) {
      module.file = std::filesystem::absolute(module.file).lexically_normal().string();
    }
    module.parsed = parseFile(module.source, module.file);
    if (module.parsed.ok) module.exports = lsp_completion::exports(module.source, module.file);
  }
  auto inserted = project.modules.emplace(path, std::move(module));
  return inserted.first->second;
}

void addBinding(Project& project, const std::string& name, const std::string& module,
                BindingKind kind) {
  const Module& loaded = loadModule(project, module);
  project.bindings.push_back(Binding{name, module, loaded.file, kind});
}

void collectBindings(Project& project) {
  const auto* block =
      project.root.program ? std::get_if<BlockStmt>(&project.root.program->node) : nullptr;
  if (block == nullptr) return;
  for (const StmtPtr& child : block->stmts) {
    const auto* import = std::get_if<ImportStmt>(&child->node);
    if (import == nullptr) continue;
    project.importLines.insert(child->line - 1);
    std::string file;
    std::string message;
    if (project.resolver == nullptr || !project.resolver->resolve(import->module, file, message)) {
      continue;
    }
    loadModule(project, import->module);
    if (import->mode == ImportStmt::Mode::Selective) {
      for (const std::string& name : import->names) {
        addBinding(project, name, import->module, BindingKind::Selective);
      }
      continue;
    }
    if (import->mode == ImportStmt::Mode::Wildcard) {
      addBinding(project, std::string(), import->module, BindingKind::Wildcard);
      continue;
    }
    if (!import->alias.empty()) {
      addBinding(project, import->alias, import->module, BindingKind::Namespace);
      continue;
    }
    addBinding(project, import->module, import->module, BindingKind::Namespace);
    const size_t dot = import->module.rfind('.');
    if (dot != std::string::npos) {
      const std::string shortName = import->module.substr(dot + 1);
      if (shortName != import->module.substr(0, import->module.find('.'))) {
        addBinding(project, shortName, import->module, BindingKind::Namespace);
      }
    }
  }
}

Project buildProject(const std::string& source, const std::string& name, const std::string& argv0) {
  Project project;
  project.rootFile = name;
  project.rootSource = source;
  project.root = parseFile(source, name);
  std::string moduleRoot = projectConfig.moduleRoot;
  if (moduleRoot.empty()) {
    if (const char* configured = std::getenv("OSKEL_MODULE_ROOT");
        configured != nullptr && *configured != '\0') {
      moduleRoot = configured;
    }
  }
  const bool isFile = !name.empty() && name[0] != '<';
  const std::string projectDir =
      !moduleRoot.empty() ? moduleRoot : (isFile ? directoryOf(name) : std::string("."));
  const std::string packages =
      projectConfig.packagesDir.empty() ? packagesDir() : projectConfig.packagesDir;
  project.resolver = std::make_unique<ModuleResolver>(projectDir, standardLibraryDir(argv0),
                                                      packages, hostPlatformName());
  if (project.root.ok) collectBindings(project);
  return project;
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

lsp_completion::Location tokenLocation(const Token& token) {
  lsp_completion::Location location;
  location.line = token.line - 1;
  location.col = token.col - 1;
  location.endLine = location.line;
  location.endCol = location.col + std::max(1, static_cast<int>(token.lexeme.size()));
  location.valid = true;
  return location;
}

lsp_completion::Location exportLocation(const lsp_completion::Export& entry) {
  lsp_completion::Location location;
  if (entry.line <= 0 || entry.col <= 0) return location;
  location.line = entry.line - 1;
  location.col = entry.col - 1;
  location.endLine = location.line;
  location.endCol = location.col + std::max(1, static_cast<int>(entry.name.size()));
  location.valid = true;
  return location;
}

struct Target {
  bool found = false;
  bool imported = false;
  std::string module;
  int declLine = 0;
  int declCol = 0;
  std::string file;
  lsp_completion::Location range;
  std::string detail;
  int kind = lsp_completion::Text;
};

const Binding* findNamespace(const Project& project, const std::string& name) {
  for (const Binding& binding : project.bindings) {
    if (binding.kind == BindingKind::Namespace && binding.name == name) return &binding;
  }
  return nullptr;
}

const Binding* findSelective(const Project& project, const std::string& name) {
  for (const Binding& binding : project.bindings) {
    if (binding.kind == BindingKind::Selective && binding.name == name) return &binding;
  }
  return nullptr;
}

const lsp_completion::Export* findExport(const Project& project, const std::string& module,
                                         const std::string& name) {
  auto found = project.modules.find(module);
  if (found == project.modules.end()) return nullptr;
  for (const lsp_completion::Export& entry : found->second.exports) {
    if (entry.name == name) return &entry;
  }
  return nullptr;
}

Target targetForExport(const Project& project, const std::string& module, const std::string& name) {
  Target target;
  const lsp_completion::Export* entry = findExport(project, module, name);
  if (entry == nullptr) return target;
  auto found = project.modules.find(module);
  if (found == project.modules.end()) return target;
  target.found = true;
  target.imported = true;
  target.module = module;
  target.declLine = entry->line;
  target.declCol = entry->col;
  target.file = found->second.file;
  target.range = exportLocation(*entry);
  target.detail = entry->detail;
  target.kind = entry->kind;
  return target;
}

void modulePathFromReceiver(const std::vector<Token>& tokens, int index,
                            std::vector<std::string>* segments) {
  segments->clear();
  int cursor = index - 2;
  while (cursor >= 0 && tokens[static_cast<size_t>(cursor)].type == Tok::Ident) {
    segments->push_back(tokens[static_cast<size_t>(cursor)].lexeme);
    if (cursor >= 1 && tokens[static_cast<size_t>(cursor - 1)].type == Tok::Dot) {
      cursor -= 2;
      continue;
    }
    break;
  }
}

Target resolveTarget(const Project& project, const Token& token, int index, int line,
                     int character) {
  Target target;
  const std::vector<Token>& tokens = project.root.tokens;
  if (token.type != Tok::Ident) return target;
  const Token* previous = index > 0 ? &tokens[static_cast<size_t>(index - 1)] : nullptr;
  if (previous != nullptr && (previous->type == Tok::Dot || previous->type == Tok::QuestionDot)) {
    if (index >= 2) {
      const Token& receiver = tokens[static_cast<size_t>(index - 2)];
      const lsp_completion::Location shadow = lsp_completion::definition(
          project.rootSource, project.rootFile, receiver.line - 1, receiver.col - 1);
      if (shadow.valid && project.importLines.count(shadow.line) == 0) {
        const lsp_completion::Location member =
            lsp_completion::definition(project.rootSource, project.rootFile, line, character);
        if (!member.valid) return Target{};
        target.found = true;
        target.file = project.rootFile;
        target.range = member;
        return target;
      }
    }
    std::vector<std::string> segments;
    modulePathFromReceiver(tokens, index, &segments);
    for (size_t count = segments.size(); count >= 1; --count) {
      std::string candidate;
      for (size_t part = count; part > 0; --part) {
        if (!candidate.empty()) candidate += '.';
        candidate += segments[part - 1];
      }
      const Binding* binding = findNamespace(project, candidate);
      if (binding == nullptr) continue;
      target = targetForExport(project, binding->module, token.lexeme);
      if (target.found) return target;
      // The receiver names a module but the member is not one of its public
      // names: do not fall through to an unqualified wildcard lookup.
      return Target{};
    }
    const lsp_completion::Location member =
        lsp_completion::definition(project.rootSource, project.rootFile, line, character);
    if (!member.valid) return Target{};
    target.found = true;
    target.file = project.rootFile;
    target.range = member;
    return target;
  }

  // A map key, a struct-literal field and a class/struct field declaration is
  // not a reference, even when an import binds the same spelling.
  if (previous != nullptr && (previous->type == Tok::LBrace || previous->type == Tok::Comma) &&
      index + 1 < static_cast<int>(tokens.size()) &&
      tokens[static_cast<size_t>(index + 1)].type == Tok::Colon) {
    return Target{};
  }

  const lsp_completion::Location local =
      lsp_completion::definition(project.rootSource, project.rootFile, line, character);

  if (const Binding* binding = findSelective(project, token.lexeme)) {
    // The single-file index treats the selective import as a declaration, so
    // its answer points at the import line. An imported name is a use of the
    // module export, unless a real local declaration shadows it.
    if (!local.valid || project.importLines.count(local.line) != 0) {
      target = targetForExport(project, binding->module, token.lexeme);
      if (target.found) return target;
    }
  }

  if (const Binding* binding = findNamespace(project, token.lexeme)) {
    if (!local.valid || project.importLines.count(local.line) != 0) {
      target = targetForExport(project, binding->module, token.lexeme);
      if (target.found) return target;
      target.found = true;
      target.file = binding->file;
      target.range.line = 0;
      target.range.col = 0;
      target.range.endLine = 0;
      target.range.endCol = 0;
      target.range.valid = true;
      target.detail = "module " + binding->module;
      target.kind = lsp_completion::Module;
      return target;
    }
  }

  // A declaration in the open document wins over an imported name.
  if (local.valid) {
    target.found = true;
    target.file = project.rootFile;
    target.range = local;
    return target;
  }

  const lsp_completion::Export* unique = nullptr;
  for (const Binding& binding : project.bindings) {
    if (binding.kind != BindingKind::Wildcard) continue;
    const lsp_completion::Export* entry = findExport(project, binding.module, token.lexeme);
    if (entry == nullptr) continue;
    if (unique != nullptr) return Target{};
    unique = entry;
    target = targetForExport(project, binding.module, token.lexeme);
  }
  if (unique != nullptr) return target;

  return target;
}

}  // namespace

void setProjectConfig(const std::string& moduleRoot, const std::string& packagesDir) {
  projectConfig.moduleRoot = moduleRoot;
  projectConfig.packagesDir = packagesDir;
}

namespace {

std::string lowerAscii(std::string text) {
  for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

int workspaceSymbolKind(int completionKind) {
  switch (completionKind) {
    case lsp_completion::Method:
      return 6;
    case lsp_completion::Function:
      return 12;
    case lsp_completion::Constructor:
      return 9;
    case lsp_completion::Field:
      return 8;
    case lsp_completion::Variable:
      return 13;
    case lsp_completion::Class:
      return 5;
    case lsp_completion::Interface:
      return 11;
    case lsp_completion::Module:
      return 2;
    case lsp_completion::Enum:
      return 10;
    case lsp_completion::EnumMember:
      return 22;
    case lsp_completion::Constant:
      return 14;
    case lsp_completion::Struct:
      return 23;
    default:
      return 13;
  }
}

bool skipWorkspaceDirectory(const std::string& name) {
  return name == ".git" || name == ".oskel" || name == ".openhands" || name == "node_modules" ||
         name == "target" || name == "build" || name == "out" || name == "dist";
}

}  // namespace

std::vector<WorkspaceSymbol> workspaceSymbols(const std::string& root, const std::string& query) {
  std::vector<WorkspaceSymbol> result;
  if (root.empty()) return result;
  std::error_code error;
  const std::filesystem::path base(root);
  if (!std::filesystem::is_directory(base, error)) return result;
  const std::string needle = lowerAscii(query);
  int files = 0;
  bool full = false;
  for (std::filesystem::recursive_directory_iterator
           it(base, std::filesystem::directory_options::skip_permission_denied, error),
       end;
       it != end && !full; it.increment(error)) {
    if (error) {
      error.clear();
      continue;
    }
    const std::filesystem::directory_entry& entry = *it;
    if (entry.is_directory(error)) {
      if (skipWorkspaceDirectory(entry.path().filename().string())) it.disable_recursion_pending();
      continue;
    }
    if (!entry.is_regular_file(error) || entry.path().extension() != ".oskl") continue;
    if (++files > 5000) break;
    std::string source;
    if (!readSourceFile(entry.path().string(), source)) continue;
    const std::string file =
        std::filesystem::absolute(entry.path(), error).lexically_normal().string();
    if (error) {
      error.clear();
      continue;
    }
    for (const lsp_completion::Export& exported : lsp_completion::exports(source, file)) {
      if (!needle.empty() && lowerAscii(exported.name).find(needle) == std::string::npos) continue;
      if (exported.line <= 0 || exported.col <= 0) continue;
      WorkspaceSymbol symbol;
      symbol.name = exported.name;
      symbol.kind = workspaceSymbolKind(exported.kind);
      symbol.file = file;
      symbol.range.line = exported.line - 1;
      symbol.range.col = exported.col - 1;
      symbol.range.endLine = symbol.range.line;
      symbol.range.endCol = symbol.range.col + static_cast<int>(exported.name.size());
      symbol.range.valid = true;
      result.push_back(std::move(symbol));
      if (result.size() >= 200) {
        full = true;
        break;
      }
    }
  }
  std::sort(result.begin(), result.end(),
            [](const WorkspaceSymbol& left, const WorkspaceSymbol& right) {
              if (left.file != right.file) return left.file < right.file;
              if (left.range.line != right.range.line) return left.range.line < right.range.line;
              return left.name < right.name;
            });
  return result;
}

Definition definition(const std::string& source, const std::string& name, const std::string& argv0,
                      int line, int character) {
  Definition result;
  const Project project = buildProject(source, name, argv0);
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(project.root.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) return result;
  const int index = tokenIndex(project.root.tokens, token);
  const Target target = resolveTarget(project, *token, index, line, character);
  if (!target.found) return result;
  result.valid = true;
  result.file = target.file;
  result.range = target.range;
  return result;
}

Hover hover(const std::string& source, const std::string& name, const std::string& argv0, int line,
            int character) {
  Hover result;
  const Project project = buildProject(source, name, argv0);
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(project.root.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) return result;
  const int index = tokenIndex(project.root.tokens, token);
  const Target target = resolveTarget(project, *token, index, line, character);
  if (target.found && (target.imported || !target.detail.empty())) {
    result.found = true;
    result.range = tokenLocation(*token);
    const std::string detail = target.detail.empty() ? token->lexeme : target.detail;
    result.contents = "```oskel\n" + detail + "\n```";
    return result;
  }
  const lsp_completion::Hover local = lsp_completion::hover(source, name, line, character);
  if (!local.found) return result;
  result.found = true;
  result.contents = local.contents;
  result.range = local.range;
  return result;
}

namespace {

bool importsModule(const Module& module, const std::string& path) {
  const auto* block =
      module.parsed.program ? std::get_if<BlockStmt>(&module.parsed.program->node) : nullptr;
  if (block == nullptr) return false;
  for (const StmtPtr& child : block->stmts) {
    const auto* import = std::get_if<ImportStmt>(&child->node);
    if (import != nullptr && import->module == path) return true;
  }
  return false;
}

bool sameLocation(const lsp_completion::Location& left, const lsp_completion::Location& right) {
  return left.line == right.line && left.col == right.col;
}

}  // namespace

RenameTarget prepareRename(const std::string& source, const std::string& name,
                           const std::string& argv0, int line, int character) {
  RenameTarget result;
  const Project project = buildProject(source, name, argv0);
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(project.root.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) return result;
  const int index = tokenIndex(project.root.tokens, token);
  const Target target = resolveTarget(project, *token, index, line, character);
  if (target.found && target.imported) {
    result.valid = true;
    result.placeholder = token->lexeme;
    result.range = tokenLocation(*token);
    return result;
  }
  const lsp_completion::RenameTarget local =
      lsp_completion::prepareRename(source, name, line, character);
  if (!local.valid) return result;
  result.valid = true;
  result.placeholder = local.placeholder;
  result.range = local.range;
  return result;
}

RenameResult rename(const std::string& source, const std::string& name, const std::string& argv0,
                    int line, int character, const std::string& newName) {
  RenameResult result;
  const Project project = buildProject(source, name, argv0);
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(project.root.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) {
    result.error = "there is no symbol at the cursor";
    return result;
  }
  const int index = tokenIndex(project.root.tokens, token);
  const Target target = resolveTarget(project, *token, index, line, character);
  if (!target.found) {
    result.error = "this symbol cannot be renamed";
    return result;
  }

  if (!target.imported) {
    const lsp_completion::RenameResult local =
        lsp_completion::rename(source, name, line, character, newName);
    if (!local.valid) {
      result.error = local.error.empty() ? "this symbol cannot be renamed" : local.error;
      return result;
    }
    for (const lsp_completion::Location& location : local.locations) {
      result.edits.push_back(RenameEdit{project.rootFile, location});
    }
    result.valid = true;
    return result;
  }

  auto module = project.modules.find(target.module);
  if (module == project.modules.end() || !module->second.parsed.ok) {
    result.error = "this symbol cannot be renamed";
    return result;
  }
  for (const auto& entry : project.modules) {
    if (entry.first == target.module) continue;
    if (importsModule(entry.second, target.module)) {
      result.error = "cannot rename: another module imports '" + target.module + "'";
      return result;
    }
  }

  const lsp_completion::RenameResult defining = lsp_completion::rename(
      module->second.source, module->second.file, target.declLine - 1, target.declCol - 1, newName);
  if (!defining.valid) {
    result.error = defining.error.empty() ? "this symbol cannot be renamed" : defining.error;
    return result;
  }
  for (const lsp_completion::Location& location : defining.locations) {
    result.edits.push_back(RenameEdit{module->second.file, location});
  }

  const std::string exportName = token->lexeme;
  for (size_t candidate = 0; candidate < project.root.tokens.size(); ++candidate) {
    const Token& current = project.root.tokens[candidate];
    if (current.type != Tok::Ident || current.lexeme != exportName) continue;
    const Target resolved = resolveTarget(project, current, static_cast<int>(candidate),
                                          current.line - 1, current.col - 1);
    if (!resolved.found || !resolved.imported || resolved.module != target.module ||
        resolved.declLine != target.declLine || resolved.declCol != target.declCol) {
      continue;
    }
    const lsp_completion::Location location = tokenLocation(current);
    bool duplicate = false;
    for (const RenameEdit& existing : result.edits) {
      if (existing.file == project.rootFile && sameLocation(existing.range, location)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) result.edits.push_back(RenameEdit{project.rootFile, location});
  }
  if (result.edits.empty()) {
    result.error = "this symbol cannot be renamed";
    return result;
  }
  result.valid = true;
  return result;
}

ReferencesResult references(const std::string& source, const std::string& name,
                            const std::string& argv0, int line, int character,
                            bool includeDeclaration) {
  ReferencesResult result;
  const Project project = buildProject(source, name, argv0);
  const std::string text = lineTextAt(source, line);
  const int byteColumn = utf16ColumnToByte(text, character);
  const Token* token = tokenAt(project.root.tokens, line + 1, byteColumn + 1);
  if (token == nullptr) {
    result.error = "there is no symbol at the cursor";
    return result;
  }
  const int index = tokenIndex(project.root.tokens, token);
  const Target target = resolveTarget(project, *token, index, line, character);
  if (!target.found) {
    result.error = "this symbol cannot be referenced";
    return result;
  }

  if (!target.imported) {
    const lsp_completion::RenameResult local =
        lsp_completion::references(source, name, line, character);
    if (!local.valid) {
      result.error = local.error.empty() ? "this symbol cannot be referenced" : local.error;
      return result;
    }
    for (const lsp_completion::Location& location : local.locations) {
      result.edits.push_back(RenameEdit{project.rootFile, location});
    }
  } else {
    auto module = project.modules.find(target.module);
    if (module == project.modules.end() || !module->second.parsed.ok) {
      result.error = "this symbol cannot be referenced";
      return result;
    }
    const lsp_completion::RenameResult defining = lsp_completion::references(
        module->second.source, module->second.file, target.declLine - 1, target.declCol - 1);
    if (!defining.valid) {
      result.error = defining.error.empty() ? "this symbol cannot be referenced" : defining.error;
      return result;
    }
    for (const lsp_completion::Location& location : defining.locations) {
      result.edits.push_back(RenameEdit{module->second.file, location});
    }

    const std::string exportName = token->lexeme;
    for (size_t candidate = 0; candidate < project.root.tokens.size(); ++candidate) {
      const Token& current = project.root.tokens[candidate];
      if (current.type != Tok::Ident || current.lexeme != exportName) continue;
      const Target resolved = resolveTarget(project, current, static_cast<int>(candidate),
                                            current.line - 1, current.col - 1);
      if (!resolved.found || !resolved.imported || resolved.module != target.module ||
          resolved.declLine != target.declLine || resolved.declCol != target.declCol) {
        continue;
      }
      const lsp_completion::Location location = tokenLocation(current);
      bool duplicate = false;
      for (const RenameEdit& existing : result.edits) {
        if (existing.file == project.rootFile && sameLocation(existing.range, location)) {
          duplicate = true;
          break;
        }
      }
      if (!duplicate) result.edits.push_back(RenameEdit{project.rootFile, location});
    }
  }

  if (!includeDeclaration) {
    result.edits.erase(std::remove_if(result.edits.begin(), result.edits.end(),
                                      [&](const RenameEdit& edit) {
                                        return edit.file == target.file &&
                                               sameLocation(edit.range, target.range);
                                      }),
                       result.edits.end());
  }
  result.valid = true;
  return result;
}

}  // namespace lsp_project
