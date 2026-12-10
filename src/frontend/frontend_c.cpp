#include "oskel_frontend_c.h"

#include <cerrno>
#include <cstdio>
#include <exception>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "core/errors.h"
#include "frontend/check.h"
#include "frontend/format.h"
#include "lsp_completion.h"
#include "lsp_project.h"
#include "version.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

struct oskel_frontend_result {
  std::string json;
};

namespace {

std::string jsonEscape(const std::string& text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (unsigned char c : text) {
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

std::string diagnosticJson(int severity, int line, int col, const std::string& message) {
  std::string out = "{\"severity\":";
  out += std::to_string(severity);
  out += ",\"line\":";
  out += std::to_string(line);
  out += ",\"col\":";
  out += std::to_string(col);
  out += ",\"message\":\"";
  out += jsonEscape(message);
  out += "\"}";
  return out;
}

std::string checkJson(const CompileCheck& checked) {
  std::string out = "{\"ok\":";
  out += checked.ok ? "true" : "false";
  out += ",\"diagnostics\":[";
  bool first = true;
  for (const Warning& warning : checked.warnings) {
    if (!first) out += ',';
    first = false;
    out += diagnosticJson(2, warning.line, warning.col, warning.message);
  }
  if (!checked.ok) {
    if (!first) out += ',';
    out += diagnosticJson(1, checked.error.line, checked.error.col, checked.error.message);
  }
  out += "]}";
  return out;
}

std::string errorJson(int line, int col, const std::string& message) {
  std::string out = "{\"ok\":false,\"line\":";
  out += std::to_string(line);
  out += ",\"col\":";
  out += std::to_string(col);
  out += ",\"message\":\"";
  out += jsonEscape(message);
  out += "\"}";
  return out;
}

std::string positionJson(int line, int character) {
  return "{\"line\":" + std::to_string(line) + ",\"character\":" + std::to_string(character) + "}";
}

std::string rangeJson(const lsp_completion::Location& location) {
  return "{\"start\":" + positionJson(location.line, location.col) +
         ",\"end\":" + positionJson(location.endLine, location.endCol) + "}";
}

std::string completionJson(const std::vector<lsp_completion::Item>& items) {
  std::string out = "{\"items\":[";
  bool first = true;
  for (const lsp_completion::Item& item : items) {
    if (!first) out += ',';
    first = false;
    out += "{\"label\":\"";
    out += jsonEscape(item.label);
    out += "\",\"kind\":";
    out += std::to_string(item.kind);
    if (!item.detail.empty()) {
      out += ",\"detail\":\"";
      out += jsonEscape(item.detail);
      out += "\"";
    }
    out += "}";
  }
  out += "]}";
  return out;
}

std::string signatureHelpJson(const lsp_completion::SignatureHelp& help) {
  std::string out = "{\"signatures\":[";
  bool first = true;
  for (const lsp_completion::Signature& signature : help.signatures) {
    if (!first) out += ',';
    first = false;
    out += "{\"label\":\"";
    out += jsonEscape(signature.label);
    out += "\",\"parameters\":[";
    bool firstParameter = true;
    for (const lsp_completion::SignatureParameter& parameter : signature.parameters) {
      if (!firstParameter) out += ',';
      firstParameter = false;
      out += "{\"label\":\"";
      out += jsonEscape(parameter.label);
      out += "\"}";
    }
    out += "]}";
  }
  out += "]";
  if (!help.signatures.empty()) {
    out += ",\"activeSignature\":";
    out += std::to_string(help.activeSignature);
    out += ",\"activeParameter\":";
    out += std::to_string(help.activeParameter);
  }
  out += "}";
  return out;
}

std::string hoverJson(const lsp_completion::Hover& info) {
  if (!info.found) return "{\"found\":false}";
  return "{\"found\":true,\"contents\":\"" + jsonEscape(info.contents) +
         "\",\"range\":" + rangeJson(info.range) + "}";
}

std::string definitionProjectJson(const lsp_project::Definition& definition) {
  if (!definition.valid) return "{\"valid\":false}";
  return "{\"valid\":true,\"file\":\"" + jsonEscape(definition.file) +
         "\",\"range\":" + rangeJson(definition.range) + "}";
}

std::string hoverProjectJson(const lsp_project::Hover& info) {
  if (!info.found) return "{\"found\":false}";
  return "{\"found\":true,\"contents\":\"" + jsonEscape(info.contents) +
         "\",\"range\":" + rangeJson(info.range) + "}";
}

std::string definitionJson(const lsp_completion::Location& location) {
  if (!location.valid) return "{\"valid\":false}";
  return "{\"valid\":true,\"range\":" + rangeJson(location) + "}";
}

std::string prepareRenameJson(const lsp_completion::RenameTarget& target) {
  if (!target.valid) return "{\"valid\":false}";
  return "{\"valid\":true,\"placeholder\":\"" + jsonEscape(target.placeholder) +
         "\",\"range\":" + rangeJson(target.range) + "}";
}

std::string filesJson(const std::vector<lsp_project::RenameEdit>& edits) {
  std::vector<std::pair<std::string, std::vector<lsp_completion::Location>>> files;
  for (const lsp_project::RenameEdit& edit : edits) {
    auto found = files.end();
    for (auto it = files.begin(); it != files.end(); ++it) {
      if (it->first == edit.file) {
        found = it;
        break;
      }
    }
    if (found == files.end()) {
      files.emplace_back(edit.file, std::vector<lsp_completion::Location>{});
      found = files.end() - 1;
    }
    found->second.push_back(edit.range);
  }
  std::string out = "[";
  bool firstFile = true;
  for (const auto& entry : files) {
    if (!firstFile) out += ',';
    firstFile = false;
    out += "{\"file\":\"" + jsonEscape(entry.first) + "\",\"locations\":[";
    bool firstLocation = true;
    for (const lsp_completion::Location& location : entry.second) {
      if (!firstLocation) out += ',';
      firstLocation = false;
      out += rangeJson(location);
    }
    out += "]}";
  }
  out += "]";
  return out;
}

std::string renameProjectJson(const lsp_project::RenameResult& result) {
  if (!result.valid) {
    return "{\"valid\":false,\"error\":\"" + jsonEscape(result.error) + "\"}";
  }
  return "{\"valid\":true,\"files\":" + filesJson(result.edits) + "}";
}

std::string documentSymbolJson(const lsp_completion::DocumentSymbol& symbol) {
  std::string out = "{\"name\":\"" + jsonEscape(symbol.name) + "\",\"detail\":\"" +
                    jsonEscape(symbol.detail) + "\",\"kind\":" + std::to_string(symbol.kind) +
                    ",\"range\":" + rangeJson(symbol.range) +
                    ",\"selectionRange\":" + rangeJson(symbol.selectionRange) + ",\"children\":[";
  bool first = true;
  for (const lsp_completion::DocumentSymbol& child : symbol.children) {
    if (!first) out += ',';
    first = false;
    out += documentSymbolJson(child);
  }
  out += "]}";
  return out;
}

std::string documentHighlightsJson(
    const std::vector<lsp_completion::DocumentHighlight>& highlights) {
  std::string out = "{\"highlights\":[";
  bool first = true;
  for (const lsp_completion::DocumentHighlight& highlight : highlights) {
    if (!first) out += ',';
    first = false;
    out += "{\"range\":" + rangeJson(highlight.range) +
           ",\"kind\":" + std::to_string(highlight.kind) + "}";
  }
  out += "]}";
  return out;
}

std::string foldingRangesJson(const std::vector<lsp_completion::FoldingRange>& ranges) {
  std::string out = "{\"ranges\":[";
  bool first = true;
  for (const lsp_completion::FoldingRange& range : ranges) {
    if (!first) out += ',';
    first = false;
    out += "{\"startLine\":" + std::to_string(range.startLine) +
           ",\"endLine\":" + std::to_string(range.endLine) + ",\"kind\":\"" +
           jsonEscape(range.kind) + "\"}";
  }
  out += "]}";
  return out;
}

std::string documentSymbolsJson(const std::vector<lsp_completion::DocumentSymbol>& symbols) {
  std::string out = "{\"symbols\":[";
  bool first = true;
  for (const lsp_completion::DocumentSymbol& symbol : symbols) {
    if (!first) out += ',';
    first = false;
    out += documentSymbolJson(symbol);
  }
  out += "]}";
  return out;
}

std::string referencesProjectJson(const lsp_project::ReferencesResult& result) {
  if (!result.valid) {
    return "{\"valid\":false,\"error\":\"" + jsonEscape(result.error) + "\"}";
  }
  return "{\"valid\":true,\"files\":" + filesJson(result.edits) + "}";
}

std::string renameJson(const lsp_completion::RenameResult& result) {
  if (!result.valid) {
    return "{\"valid\":false,\"error\":\"" + jsonEscape(result.error) + "\"}";
  }
  std::string out = "{\"valid\":true,\"locations\":[";
  bool first = true;
  for (const lsp_completion::Location& location : result.locations) {
    if (!first) out += ',';
    first = false;
    out += rangeJson(location);
  }
  out += "]}";
  return out;
}

std::string workspaceSymbolsJson(const std::vector<lsp_project::WorkspaceSymbol>& symbols) {
  std::string out = "{\"symbols\":[";
  bool first = true;
  for (const lsp_project::WorkspaceSymbol& symbol : symbols) {
    if (!first) out += ',';
    first = false;
    out += "{\"name\":\"" + jsonEscape(symbol.name) + "\",\"kind\":" + std::to_string(symbol.kind) +
           ",\"file\":\"" + jsonEscape(symbol.file) + "\",\"range\":" + rangeJson(symbol.range) +
           "}";
  }
  out += "]}";
  return out;
}

std::string sourceText(const char* source) { return source != nullptr ? source : ""; }

std::string sourceName(const char* name) { return name != nullptr ? name : "<lsp>"; }

oskel_frontend_result* makeResult(std::string json) {
  return new (std::nothrow) oskel_frontend_result{std::move(json)};
}

}  // namespace

extern "C" int oskel_frontend_abi_version(void) { return OSKEL_FRONTEND_C_ABI_VERSION; }

extern "C" const char* oskel_frontend_version(void) { return OSKEL_VERSION; }

extern "C" void oskel_frontend_set_project_config(const char* module_root,
                                                  const char* packages_dir) {
  lsp_project::setProjectConfig(module_root != nullptr ? module_root : "",
                                packages_dir != nullptr ? packages_dir : "");
}

extern "C" oskel_frontend_result* oskel_frontend_workspace_symbols(const char* root,
                                                                   const char* query) {
  try {
    return makeResult(workspaceSymbolsJson(
        lsp_project::workspaceSymbols(root != nullptr ? root : "", query != nullptr ? query : "")));
  } catch (const std::exception&) {
    return makeResult("{\"symbols\":[]}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_references_project(const char* source,
                                                                    const char* name,
                                                                    const char* argv0, int line,
                                                                    int character,
                                                                    int include_declaration) {
  try {
    return makeResult(referencesProjectJson(lsp_project::references(
        sourceText(source), sourceName(name), argv0 != nullptr ? argv0 : "oskel-lsp", line,
        character, include_declaration != 0)));
  } catch (const std::exception&) {
    return makeResult("{\"valid\":false,\"error\":\"cannot find references\"}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_document_symbols(const char* source,
                                                                  const char* name) {
  try {
    return makeResult(
        documentSymbolsJson(lsp_completion::documentSymbols(sourceText(source), sourceName(name))));
  } catch (const std::exception&) {
    return makeResult("{\"symbols\":[]}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_document_highlights(const char* source,
                                                                     const char* name, int line,
                                                                     int character) {
  try {
    return makeResult(documentHighlightsJson(
        lsp_completion::documentHighlights(sourceText(source), sourceName(name), line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"highlights\":[]}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_folding_ranges(const char* source,
                                                                const char* name) {
  try {
    return makeResult(
        foldingRangesJson(lsp_completion::foldingRanges(sourceText(source), sourceName(name))));
  } catch (const std::exception&) {
    return makeResult("{\"ranges\":[]}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_prepare_rename_project(const char* source,
                                                                        const char* name,
                                                                        const char* argv0, int line,
                                                                        int character) {
  try {
    const lsp_project::RenameTarget target =
        lsp_project::prepareRename(sourceText(source), sourceName(name),
                                   argv0 != nullptr ? argv0 : "oskel-lsp", line, character);
    if (!target.valid) return makeResult("{\"valid\":false}");
    return makeResult("{\"valid\":true,\"placeholder\":\"" + jsonEscape(target.placeholder) +
                      "\",\"range\":" + rangeJson(target.range) + "}");
  } catch (const std::exception&) {
    return makeResult("{\"valid\":false}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_rename_project(const char* source,
                                                                const char* name, const char* argv0,
                                                                int line, int character,
                                                                const char* new_name) {
  if (new_name == nullptr) {
    return makeResult("{\"valid\":false,\"error\":\"invalid rename\"}");
  }
  try {
    return makeResult(renameProjectJson(lsp_project::rename(sourceText(source), sourceName(name),
                                                            argv0 != nullptr ? argv0 : "oskel-lsp",
                                                            line, character, new_name)));
  } catch (const std::exception&) {
    return makeResult("{\"valid\":false,\"error\":\"cannot rename this symbol\"}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_read_stdin(int length) {
  if (length < 0) return makeResult("{\"ok\":false,\"error\":\"negative length\"}");
  std::string text(static_cast<std::size_t>(length), '\0');
  std::size_t total = 0;
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  while (total < text.size()) {
    const int got = _read(0, &text[total], static_cast<unsigned>(text.size() - total));
    if (got <= 0) break;
    total += static_cast<std::size_t>(got);
  }
#else
  while (total < text.size()) {
    const ssize_t got = ::read(STDIN_FILENO, &text[total], text.size() - total);
    if (got < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (got == 0) break;
    total += static_cast<std::size_t>(got);
  }
#endif
  if (total != text.size()) {
    return makeResult("{\"ok\":false,\"error\":\"short message body\"}");
  }
  return makeResult("{\"ok\":true,\"text\":\"" + jsonEscape(text) + "\"}");
}

extern "C" oskel_frontend_result* oskel_frontend_check(const char* source, const char* name,
                                                       const char* argv0) {
  const std::string text = sourceText(source);
  const std::string fileName = sourceName(name);
  const std::string executable = argv0 != nullptr ? argv0 : "oskel";
  std::string json;
  try {
    const CompileCheck checked = checkProgram(text, fileName, executable, TypeRule::Auto);
    json = checkJson(checked);
  } catch (const CompileError& error) {
    json = errorJson(error.line, error.col, error.message);
  } catch (const std::exception& error) {
    json = errorJson(1, 1, error.what());
  }
  return makeResult(std::move(json));
}

extern "C" oskel_frontend_result* oskel_frontend_format(const char* source) {
  const std::string text = sourceText(source);
  std::string json;
  try {
    const std::string formatted = oskel_fmt::formatSource(text);
    json = "{\"ok\":true,\"text\":\"";
    json += jsonEscape(formatted);
    json += "\"}";
  } catch (const CompileError& error) {
    json = errorJson(error.line, error.col, error.message);
  } catch (const std::exception& error) {
    json = errorJson(1, 1, error.what());
  }
  return makeResult(std::move(json));
}

extern "C" oskel_frontend_result* oskel_frontend_complete(const char* source, const char* name,
                                                          int line, int character) {
  try {
    return makeResult(completionJson(
        lsp_completion::complete(sourceText(source), sourceName(name), line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"items\":[]}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_signature_help(const char* source,
                                                                const char* name, int line,
                                                                int character) {
  try {
    return makeResult(signatureHelpJson(
        lsp_completion::signatureHelp(sourceText(source), sourceName(name), line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"signatures\":[]}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_hover(const char* source, const char* name,
                                                       int line, int character) {
  try {
    return makeResult(
        hoverJson(lsp_completion::hover(sourceText(source), sourceName(name), line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"found\":false}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_definition(const char* source, const char* name,
                                                            int line, int character) {
  try {
    return makeResult(definitionJson(
        lsp_completion::definition(sourceText(source), sourceName(name), line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"valid\":false}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_definition_project(const char* source,
                                                                    const char* name,
                                                                    const char* argv0, int line,
                                                                    int character) {
  try {
    return makeResult(definitionProjectJson(
        lsp_project::definition(sourceText(source), sourceName(name),
                                argv0 != nullptr ? argv0 : "oskel-lsp", line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"valid\":false}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_hover_project(const char* source, const char* name,
                                                               const char* argv0, int line,
                                                               int character) {
  try {
    return makeResult(hoverProjectJson(lsp_project::hover(sourceText(source), sourceName(name),
                                                          argv0 != nullptr ? argv0 : "oskel-lsp",
                                                          line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"found\":false}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_prepare_rename(const char* source,
                                                                const char* name, int line,
                                                                int character) {
  try {
    return makeResult(prepareRenameJson(
        lsp_completion::prepareRename(sourceText(source), sourceName(name), line, character)));
  } catch (const std::exception&) {
    return makeResult("{\"valid\":false}");
  }
}

extern "C" oskel_frontend_result* oskel_frontend_rename(const char* source, const char* name,
                                                        int line, int character,
                                                        const char* new_name) {
  if (new_name == nullptr) {
    return makeResult("{\"valid\":false,\"error\":\"invalid rename\"}");
  }
  try {
    return makeResult(renameJson(
        lsp_completion::rename(sourceText(source), sourceName(name), line, character, new_name)));
  } catch (const std::exception&) {
    return makeResult("{\"valid\":false,\"error\":\"cannot rename this symbol\"}");
  }
}

extern "C" const char* oskel_frontend_result_json(const oskel_frontend_result* result) {
  return result != nullptr ? result->json.c_str() : nullptr;
}

extern "C" void oskel_frontend_result_free(oskel_frontend_result* result) { delete result; }
