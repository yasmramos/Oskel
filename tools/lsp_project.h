#pragma once

#include <string>
#include <vector>

#include "lsp_completion.h"

namespace lsp_project {

// Workspace overrides for the project queries. Empty fields fall back to the
// document's directory, `$OSKEL_MODULE_ROOT` and `$OSKEL_PACKAGES`. The LSP
// server sets them from `initializationOptions`/`rootUri` and
// `workspace/didChangeConfiguration`; one server owns one workspace.
struct ProjectConfig {
  std::string moduleRoot;
  std::string packagesDir;
};

void setProjectConfig(const std::string& moduleRoot, const std::string& packagesDir);

struct WorkspaceSymbol {
  std::string name;
  int kind = 0;
  std::string file;
  lsp_completion::Location range;
};

// Top-level declarations across every `.oskl` file under `root`, filtered by a
// case-insensitive substring. Build artifacts, VCS metadata and dependency
// directories are skipped; the result is capped so a huge tree cannot stall
// the editor.
std::vector<WorkspaceSymbol> workspaceSymbols(const std::string& root, const std::string& query);

struct Definition {
  bool valid = false;
  std::string file;
  lsp_completion::Location range;
};

struct Hover {
  bool found = false;
  std::string contents;
  lsp_completion::Location range;
};

// Resolves a name against the document's import graph, not only the open
// document. `name` is the document path (used for module resolution) and
// `argv0` locates the shipped standard library. A same-document declaration
// falls back to the single-file index, so callers can use this everywhere.
Definition definition(const std::string& source, const std::string& name, const std::string& argv0,
                      int line, int character);

Hover hover(const std::string& source, const std::string& name, const std::string& argv0, int line,
            int character);

struct RenameTarget {
  bool valid = false;
  std::string placeholder;
  lsp_completion::Location range;
};

struct RenameEdit {
  std::string file;
  lsp_completion::Location range;
};

struct RenameResult {
  bool valid = false;
  std::string error;
  std::vector<RenameEdit> edits;
};

struct ReferencesResult {
  bool valid = false;
  std::string error;
  std::vector<RenameEdit> edits;
};

// Renames a declaration in the open document or an imported export. An
// imported rename edits the defining module and every reference in the open
// document; it refuses when another loaded module imports the same module,
// because that reference would be left behind.
RenameTarget prepareRename(const std::string& source, const std::string& name,
                           const std::string& argv0, int line, int character);

RenameResult rename(const std::string& source, const std::string& name, const std::string& argv0,
                    int line, int character, const std::string& newName);

ReferencesResult references(const std::string& source, const std::string& name,
                            const std::string& argv0, int line, int character,
                            bool includeDeclaration);

}  // namespace lsp_project
