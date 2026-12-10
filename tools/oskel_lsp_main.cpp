// `oskel-lsp`: the language server. It speaks JSON-RPC over stdin/stdout,
// publishes the front-end compiler's diagnostics and answers
// `textDocument/formatting` with the `oskel-fmt` core, so an editor sees the
// same errors and the same layout as the CLI.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "core/errors.h"
#include "frontend/check.h"
#include "frontend/cli_internal.h"
#include "frontend/format.h"
#include "lsp_completion.h"
#include "lsp_project.h"
#include "lsp_json.h"

namespace {

constexpr const char* kUsage =
    "usage: oskel-lsp [--stdio]\n"
    "\n"
    "  --stdio    speak the protocol on standard input and output (default)\n"
    "  -h, --help print this help and stop\n"
    "  --version  print the version and stop\n";

lsp::Json obj() { return lsp::Json::objectValue(); }
lsp::Json arr() { return lsp::Json::arrayValue(); }
lsp::Json str(std::string value) { return lsp::Json::stringValue(std::move(value)); }
lsp::Json num(long long value) { return lsp::Json::numberValue(value); }
lsp::Json boolean(bool value) { return lsp::Json::boolValue(value); }

std::string toLower(std::string value) {
  for (char& c : value) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return value;
}

std::string trim(const std::string& value) {
  size_t start = 0;
  while (start < value.size() && (value[start] == ' ' || value[start] == '\t')) ++start;
  size_t end = value.size();
  while (end > start && (value[end - 1] == ' ' || value[end - 1] == '\t')) --end;
  return value.substr(start, end - start);
}

int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string uriToPath(const std::string& uri) {
  const std::string prefix = "file://";
  if (uri.compare(0, prefix.size(), prefix) != 0) return uri;
  std::string path = uri.substr(prefix.size());
  if (path.compare(0, 10, "localhost/") == 0) path = path.substr(9);
  std::string decoded;
  decoded.reserve(path.size());
  for (size_t index = 0; index < path.size(); ++index) {
    if (path[index] == '%' && index + 2 < path.size()) {
      const int high = hexDigit(path[index + 1]);
      const int low = hexDigit(path[index + 2]);
      if (high >= 0 && low >= 0) {
        decoded += static_cast<char>((high << 4) | low);
        index += 2;
        continue;
      }
    }
    decoded += path[index];
  }
#ifdef _WIN32
  if (decoded.size() >= 3 && decoded[0] == '/' && decoded[2] == ':') decoded.erase(0, 1);
#endif
  return decoded;
}

std::string lineAt(const std::string& text, size_t line) {
  size_t start = 0;
  for (size_t index = 0; index < line; ++index) {
    const size_t newline = text.find('\n', start);
    if (newline == std::string::npos) return std::string();
    start = newline + 1;
  }
  size_t end = text.find('\n', start);
  if (end == std::string::npos) end = text.size();
  return text.substr(start, end - start);
}

size_t lastLineIndex(const std::string& text) {
  return static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
}

size_t utf16ColumnToByte(const std::string& line, int character) {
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
  return index;
}

size_t offsetAt(const std::string& text, int line, int character) {
  size_t start = 0;
  for (int current = 0; current < line; ++current) {
    const size_t newline = text.find('\n', start);
    if (newline == std::string::npos) return text.size();
    start = newline + 1;
  }
  const size_t end = text.find('\n', start);
  const size_t lineEnd = end == std::string::npos ? text.size() : end;
  return start + utf16ColumnToByte(text.substr(start, lineEnd - start), character);
}

std::string applyContentChange(const std::string& text, const lsp::Json& change) {
  const lsp::Json* replacement = change.find("text");
  if (replacement == nullptr || !replacement->isString()) return text;
  const lsp::Json* range = change.find("range");
  if (range == nullptr || !range->isObject()) return replacement->string;
  const lsp::Json* start = range->find("start");
  const lsp::Json* end = range->find("end");
  if (start == nullptr || end == nullptr || !start->isObject() || !end->isObject()) {
    return replacement->string;
  }
  const lsp::Json* startLine = start->find("line");
  const lsp::Json* startCharacter = start->find("character");
  const lsp::Json* endLine = end->find("line");
  const lsp::Json* endCharacter = end->find("character");
  if (startLine == nullptr || startCharacter == nullptr || endLine == nullptr ||
      endCharacter == nullptr || !startLine->isNumber() || !startCharacter->isNumber() ||
      !endLine->isNumber() || !endCharacter->isNumber()) {
    return text;
  }
  size_t startOffset = offsetAt(text, static_cast<int>(startLine->intValue),
                                static_cast<int>(startCharacter->intValue));
  size_t endOffset =
      offsetAt(text, static_cast<int>(endLine->intValue), static_cast<int>(endCharacter->intValue));
  if (startOffset > endOffset) std::swap(startOffset, endOffset);
  return text.substr(0, startOffset) + replacement->string + text.substr(endOffset);
}

int utf16Length(const std::string& line) {
  int units = 0;
  for (size_t index = 0; index < line.size();) {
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

// The compiler counts its column in UTF-8 bytes; LSP counts UTF-16 code units.
// They agree only on ASCII, so an accent earlier in the line would otherwise
// move the squiggle.
int byteColumnToUtf16(const std::string& line, int byteColumn) {
  if (byteColumn <= 0) return 0;
  int units = 0;
  for (size_t index = 0; index < line.size() && static_cast<int>(index) < byteColumn;) {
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

lsp::Json position(int line, int character) {
  lsp::Json value = obj();
  value.set("line", num(line));
  value.set("character", num(character));
  return value;
}

lsp::Json diagnosticRange(const std::string& text, int line1, int col1) {
  const size_t last = lastLineIndex(text);
  size_t line = line1 > 0 ? static_cast<size_t>(line1 - 1) : 0;
  if (line > last) line = last;
  const std::string lineText = lineAt(text, line);
  const int byteColumn = col1 > 0 ? col1 - 1 : 0;
  const int character = byteColumnToUtf16(lineText, byteColumn);
  const int end = std::min(character + 1, utf16Length(lineText));
  lsp::Json range = obj();
  range.set("start", position(static_cast<int>(line), character));
  range.set("end", position(static_cast<int>(line), end));
  return range;
}

lsp::Json diagnostic(const std::string& text, int line, int col, int severity,
                     const std::string& message) {
  lsp::Json value = obj();
  value.set("range", diagnosticRange(text, line, col));
  value.set("severity", num(severity));
  value.set("source", str("oskel"));
  value.set("message", str(message));
  return value;
}

lsp::Json fullRange(const std::string& text) {
  const size_t last = lastLineIndex(text);
  lsp::Json range = obj();
  range.set("start", position(0, 0));
  range.set("end", position(static_cast<int>(last), utf16Length(lineAt(text, last))));
  return range;
}

std::string pathToUri(const std::string& path) {
  std::string normalized = path;
  for (char& c : normalized) {
    if (c == '\\') c = '/';
  }
  if (normalized.size() >= 3 && normalized[0] == '/' &&
      std::isalpha(static_cast<unsigned char>(normalized[1])) && normalized[2] == ':') {
    normalized.erase(0, 1);
  }
  if (!normalized.empty() && normalized[0] == '/') return "file://" + normalized;
  return "file:///" + normalized;
}

lsp::Json rangeJson(const lsp_completion::Location& location) {
  lsp::Json range = obj();
  range.set("start", position(location.line, location.col));
  range.set("end", position(location.endLine, location.endCol));
  return range;
}

const lsp::Json* paramsOf(const lsp::Json& message);

void cursorPosition(const lsp::Json& message, int& line, int& character) {
  line = 0;
  character = 0;
  const lsp::Json* params = paramsOf(message);
  const lsp::Json* cursor = params != nullptr ? params->find("position") : nullptr;
  if (cursor == nullptr || !cursor->isObject()) return;
  const lsp::Json* lineValue = cursor->find("line");
  const lsp::Json* characterValue = cursor->find("character");
  if (lineValue != nullptr && lineValue->isNumber()) {
    line = static_cast<int>(lineValue->intValue);
  }
  if (characterValue != nullptr && characterValue->isNumber()) {
    character = static_cast<int>(characterValue->intValue);
  }
}

void send(const lsp::Json& message) {
  const std::string body = lsp::writeJson(message);
  std::cout << "Content-Length: " << body.size() << "\r\n\r\n";
  std::cout.write(body.data(), static_cast<std::streamsize>(body.size()));
  std::cout.flush();
}

void sendResult(const lsp::Json& id, const lsp::Json& result) {
  lsp::Json response = obj();
  response.set("jsonrpc", str("2.0"));
  response.set("id", id);
  response.set("result", result);
  send(response);
}

void sendError(const lsp::Json& id, int code, const std::string& message) {
  lsp::Json error = obj();
  error.set("code", num(code));
  error.set("message", str(message));
  lsp::Json response = obj();
  response.set("jsonrpc", str("2.0"));
  response.set("id", id);
  response.set("error", error);
  send(response);
}

bool readMessage(std::string& body) {
  std::string line;
  size_t length = 0;
  bool haveLength = false;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) break;
    const size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    const std::string name = toLower(trim(line.substr(0, colon)));
    const std::string value = trim(line.substr(colon + 1));
    if (name == "content-length") {
      try {
        length = static_cast<size_t>(std::stoull(value));
        haveLength = true;
      } catch (...) {
        return false;
      }
    }
  }
  if (!haveLength) return false;
  body.resize(length);
  std::cin.read(&body[0], static_cast<std::streamsize>(length));
  return std::cin.gcount() == static_cast<std::streamsize>(length);
}

struct Document {
  std::string uri;
  std::string text;
  int version = 0;
};

void publishDiagnostics(const Document& document) {
  std::vector<lsp::Json> diagnostics;
  CompileCheck checked;
  try {
    checked = checkProgram(document.text, uriToPath(document.uri), "oskel-lsp", TypeRule::Auto);
  } catch (const CompileError& error) {
    diagnostics.push_back(diagnostic(document.text, error.line, error.col, 1, error.message));
  }
  if (!checked.ok && diagnostics.empty()) {
    diagnostics.push_back(
        diagnostic(document.text, checked.error.line, checked.error.col, 1, checked.error.message));
  }
  if (checked.ok) {
    for (const Warning& warning : checked.warnings) {
      diagnostics.push_back(
          diagnostic(document.text, warning.line, warning.col, 2, warning.message));
    }
  }

  lsp::Json items = arr();
  for (lsp::Json& item : diagnostics) items.array.push_back(std::move(item));

  lsp::Json params = obj();
  params.set("uri", str(document.uri));
  if (document.version > 0) params.set("version", num(document.version));
  params.set("diagnostics", std::move(items));

  lsp::Json notification = obj();
  notification.set("jsonrpc", str("2.0"));
  notification.set("method", str("textDocument/publishDiagnostics"));
  notification.set("params", std::move(params));
  send(notification);
}

const lsp::Json* paramsOf(const lsp::Json& message) {
  const lsp::Json* params = message.find("params");
  return params != nullptr && params->isObject() ? params : nullptr;
}

const lsp::Json* textDocumentOf(const lsp::Json& message) {
  const lsp::Json* params = paramsOf(message);
  if (params == nullptr) return nullptr;
  const lsp::Json* document = params->find("textDocument");
  return document != nullptr && document->isObject() ? document : nullptr;
}

void applyProjectConfiguration(const lsp::Json* options, const std::string& fallbackRoot) {
  const lsp::Json* settings = options;
  if (settings != nullptr && settings->isObject()) {
    const lsp::Json* nested = settings->find("oskel");
    if (nested != nullptr && nested->isObject()) settings = nested;
  }
  std::string moduleRoot = fallbackRoot;
  std::string packagesDir;
  if (settings != nullptr && settings->isObject()) {
    if (const lsp::Json* value = settings->find("moduleRoot");
        value != nullptr && value->isString()) {
      moduleRoot = value->string;
    }
    if (const lsp::Json* value = settings->find("packagesDir");
        value != nullptr && value->isString()) {
      packagesDir = value->string;
    }
  }
  lsp_project::setProjectConfig(moduleRoot, packagesDir);
}

}  // namespace

int main(int argc, char** argv) {
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "-h" || argument == "--help") {
      std::cout << kUsage;
      return 0;
    }
    if (argument == "--version") {
      std::cout << "oskel-lsp " << kVersion << "\n";
      return 0;
    }
    if (argument == "--stdio") continue;
    std::cerr << "oskel-lsp: unknown option '" << argument << "'\n" << kUsage;
    return 2;
  }

#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif

  std::map<std::string, Document> documents;
  bool shutdownRequested = false;
  std::string workspaceRoot;
  std::string body;

  while (readMessage(body)) {
    lsp::Json message;
    std::string parseError;
    if (!lsp::parseJson(body, message, parseError)) {
      sendError(lsp::Json::nullValue(), -32700, "Parse error: " + parseError);
      continue;
    }

    const lsp::Json* method = message.find("method");
    const lsp::Json* id = message.find("id");
    if (method == nullptr || !method->isString()) {
      if (id != nullptr) sendError(*id, -32600, "Invalid Request");
      continue;
    }
    const std::string name = method->string;

    if (name == "exit") {
      return shutdownRequested ? 0 : 1;
    }
    if (shutdownRequested) {
      if (id != nullptr) sendError(*id, -32600, "Invalid Request");
      continue;
    }

    if (name == "initialize") {
      const lsp::Json* initParams = paramsOf(message);
      const lsp::Json* rootUri = initParams != nullptr ? initParams->find("rootUri") : nullptr;
      const lsp::Json* rootPath = initParams != nullptr ? initParams->find("rootPath") : nullptr;
      if (rootUri != nullptr && rootUri->isString()) {
        workspaceRoot = uriToPath(rootUri->string);
      } else if (rootPath != nullptr && rootPath->isString()) {
        workspaceRoot = rootPath->string;
      }
      applyProjectConfiguration(
          initParams != nullptr ? initParams->find("initializationOptions") : nullptr,
          workspaceRoot);
      lsp::Json sync = obj();
      sync.set("openClose", boolean(true));
      sync.set("change", num(2));
      lsp::Json capabilities = obj();
      capabilities.set("textDocumentSync", std::move(sync));
      capabilities.set("documentFormattingProvider", boolean(true));
      lsp::Json triggers = arr();
      triggers.array.push_back(str("."));
      triggers.array.push_back(str("@"));
      lsp::Json completion = obj();
      completion.set("triggerCharacters", std::move(triggers));
      completion.set("resolveProvider", boolean(false));
      capabilities.set("completionProvider", std::move(completion));
      lsp::Json signatureTriggers = arr();
      signatureTriggers.array.push_back(str("("));
      signatureTriggers.array.push_back(str(","));
      lsp::Json retriggerTriggers = arr();
      retriggerTriggers.array.push_back(str(","));
      lsp::Json signature = obj();
      signature.set("triggerCharacters", std::move(signatureTriggers));
      signature.set("retriggerCharacters", std::move(retriggerTriggers));
      capabilities.set("signatureHelpProvider", std::move(signature));
      capabilities.set("hoverProvider", boolean(true));
      capabilities.set("definitionProvider", boolean(true));
      capabilities.set("referencesProvider", boolean(true));
      capabilities.set("documentHighlightProvider", boolean(true));
      capabilities.set("documentSymbolProvider", boolean(true));
      capabilities.set("foldingRangeProvider", boolean(true));
      capabilities.set("workspaceSymbolProvider", boolean(true));
      lsp::Json renameProvider = obj();
      renameProvider.set("prepareProvider", boolean(true));
      capabilities.set("renameProvider", std::move(renameProvider));

      lsp::Json info = obj();
      info.set("name", str("oskel-lsp"));
      info.set("version", str(kVersion));

      lsp::Json result = obj();
      result.set("capabilities", std::move(capabilities));
      result.set("serverInfo", std::move(info));
      if (id != nullptr) sendResult(*id, result);
      continue;
    }

    if (name == "initialized" || name == "$/cancelRequest") {
      continue;
    }

    if (name == "workspace/didChangeConfiguration") {
      const lsp::Json* params = paramsOf(message);
      applyProjectConfiguration(params != nullptr ? params->find("settings") : nullptr,
                                workspaceRoot);
      continue;
    }

    if (name == "workspace/symbol") {
      if (id == nullptr) continue;
      const lsp::Json* params = paramsOf(message);
      const lsp::Json* query = params != nullptr ? params->find("query") : nullptr;
      std::string root = workspaceRoot;
      if (root.empty() && !documents.empty()) {
        root = std::filesystem::path(uriToPath(documents.begin()->first)).parent_path().string();
      }
      const std::vector<lsp_project::WorkspaceSymbol> symbols = lsp_project::workspaceSymbols(
          root, query != nullptr && query->isString() ? query->string : std::string());
      lsp::Json result = arr();
      for (const lsp_project::WorkspaceSymbol& symbol : symbols) {
        lsp::Json location = obj();
        location.set("uri", str(pathToUri(symbol.file)));
        location.set("range", rangeJson(symbol.range));
        lsp::Json item = obj();
        item.set("name", str(symbol.name));
        item.set("kind", num(symbol.kind));
        item.set("location", std::move(location));
        result.array.push_back(std::move(item));
      }
      sendResult(*id, result);
      continue;
    }

    if (name == "shutdown") {
      shutdownRequested = true;
      if (id != nullptr) sendResult(*id, lsp::Json::nullValue());
      continue;
    }

    if (name == "textDocument/didOpen") {
      const lsp::Json* document = textDocumentOf(message);
      if (document == nullptr) continue;
      const lsp::Json* uri = document->find("uri");
      const lsp::Json* text = document->find("text");
      if (uri == nullptr || !uri->isString() || text == nullptr || !text->isString()) continue;
      Document opened;
      opened.uri = uri->string;
      opened.text = text->string;
      const lsp::Json* version = document->find("version");
      if (version != nullptr && version->isNumber())
        opened.version = static_cast<int>(version->intValue);
      documents[opened.uri] = opened;
      publishDiagnostics(opened);
      continue;
    }

    if (name == "textDocument/didChange") {
      const lsp::Json* params = paramsOf(message);
      const lsp::Json* document = textDocumentOf(message);
      if (params == nullptr || document == nullptr) continue;
      const lsp::Json* uri = document->find("uri");
      if (uri == nullptr || !uri->isString()) continue;
      auto found = documents.find(uri->string);
      if (found == documents.end()) continue;
      const lsp::Json* changes = params->find("contentChanges");
      if (changes != nullptr && changes->isArray()) {
        for (const lsp::Json& change : changes->array) {
          found->second.text = applyContentChange(found->second.text, change);
        }
      }
      const lsp::Json* version = document->find("version");
      if (version != nullptr && version->isNumber()) {
        found->second.version = static_cast<int>(version->intValue);
      }
      publishDiagnostics(found->second);
      continue;
    }

    if (name == "textDocument/didSave") {
      const lsp::Json* document = textDocumentOf(message);
      if (document == nullptr) continue;
      const lsp::Json* uri = document->find("uri");
      if (uri == nullptr || !uri->isString()) continue;
      auto found = documents.find(uri->string);
      if (found == documents.end()) continue;
      const lsp::Json* params = paramsOf(message);
      const lsp::Json* text = params != nullptr ? params->find("text") : nullptr;
      if (text != nullptr && text->isString()) found->second.text = text->string;
      publishDiagnostics(found->second);
      continue;
    }

    if (name == "textDocument/didClose") {
      const lsp::Json* document = textDocumentOf(message);
      if (document == nullptr) continue;
      const lsp::Json* uri = document->find("uri");
      if (uri == nullptr || !uri->isString()) continue;
      documents.erase(uri->string);
      Document closed;
      closed.uri = uri->string;
      publishDiagnostics(closed);
      continue;
    }

    if (name == "textDocument/completion") {
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (id == nullptr) continue;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, arr());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, arr());
        continue;
      }
      int line = 0;
      int character = 0;
      const lsp::Json* params = paramsOf(message);
      const lsp::Json* cursor = params != nullptr ? params->find("position") : nullptr;
      if (cursor != nullptr && cursor->isObject()) {
        const lsp::Json* lineValue = cursor->find("line");
        const lsp::Json* characterValue = cursor->find("character");
        if (lineValue != nullptr && lineValue->isNumber()) {
          line = static_cast<int>(lineValue->intValue);
        }
        if (characterValue != nullptr && characterValue->isNumber()) {
          character = static_cast<int>(characterValue->intValue);
        }
      }
      std::vector<lsp_completion::Item> candidates;
      try {
        candidates = lsp_completion::complete(found->second.text, uriToPath(found->second.uri),
                                              line, character);
      } catch (const std::exception&) {
        candidates.clear();
      }
      lsp::Json items = arr();
      for (const lsp_completion::Item& candidate : candidates) {
        lsp::Json item = obj();
        item.set("label", str(candidate.label));
        item.set("kind", num(candidate.kind));
        if (!candidate.detail.empty()) item.set("detail", str(candidate.detail));
        items.array.push_back(std::move(item));
      }
      lsp::Json result = obj();
      result.set("isIncomplete", boolean(false));
      result.set("items", std::move(items));
      sendResult(*id, result);
      continue;
    }

    if (name == "textDocument/signatureHelp") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      int line = 0;
      int character = 0;
      cursorPosition(message, line, character);
      try {
        const lsp_completion::SignatureHelp help = lsp_completion::signatureHelp(
            found->second.text, uriToPath(found->second.uri), line, character);
        if (!help.valid || help.signatures.empty()) {
          sendResult(*id, lsp::Json::nullValue());
          continue;
        }
        lsp::Json signatures = arr();
        for (const lsp_completion::Signature& signature : help.signatures) {
          lsp::Json parameters = arr();
          for (const lsp_completion::SignatureParameter& parameter : signature.parameters) {
            lsp::Json entry = obj();
            entry.set("label", str(parameter.label));
            parameters.array.push_back(std::move(entry));
          }
          lsp::Json entry = obj();
          entry.set("label", str(signature.label));
          entry.set("parameters", std::move(parameters));
          signatures.array.push_back(std::move(entry));
        }
        lsp::Json result = obj();
        result.set("signatures", std::move(signatures));
        result.set("activeSignature", num(help.activeSignature));
        result.set("activeParameter", num(help.activeParameter));
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/hover") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      int line = 0;
      int character = 0;
      cursorPosition(message, line, character);
      try {
        const lsp_project::Hover info = lsp_project::hover(
            found->second.text, uriToPath(found->second.uri), argv[0], line, character);
        if (!info.found) {
          sendResult(*id, lsp::Json::nullValue());
          continue;
        }
        lsp::Json contents = obj();
        contents.set("kind", str("markdown"));
        contents.set("value", str(info.contents));
        lsp::Json result = obj();
        result.set("contents", std::move(contents));
        result.set("range", rangeJson(info.range));
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/definition") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      int line = 0;
      int character = 0;
      cursorPosition(message, line, character);
      try {
        const lsp_project::Definition location = lsp_project::definition(
            found->second.text, uriToPath(found->second.uri), argv[0], line, character);
        if (!location.valid) {
          sendResult(*id, lsp::Json::nullValue());
          continue;
        }
        lsp::Json target = obj();
        target.set("uri", str(pathToUri(location.file)));
        target.set("range", rangeJson(location.range));
        lsp::Json result = arr();
        result.array.push_back(std::move(target));
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/foldingRange") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      try {
        const std::vector<lsp_completion::FoldingRange> ranges =
            lsp_completion::foldingRanges(found->second.text, uriToPath(found->second.uri));
        lsp::Json result = arr();
        for (const lsp_completion::FoldingRange& range : ranges) {
          lsp::Json node = obj();
          node.set("startLine", lsp::Json::numberValue(range.startLine));
          node.set("endLine", lsp::Json::numberValue(range.endLine));
          node.set("kind", str(range.kind));
          result.array.push_back(std::move(node));
        }
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/documentSymbol") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      try {
        const std::vector<lsp_completion::DocumentSymbol> symbols =
            lsp_completion::documentSymbols(found->second.text, uriToPath(found->second.uri));
        std::function<lsp::Json(const lsp_completion::DocumentSymbol&)> toJson =
            [&](const lsp_completion::DocumentSymbol& symbol) {
              lsp::Json node = obj();
              node.set("name", str(symbol.name));
              node.set("detail", str(symbol.detail));
              node.set("kind", lsp::Json::numberValue(symbol.kind));
              node.set("range", rangeJson(symbol.range));
              node.set("selectionRange", rangeJson(symbol.selectionRange));
              lsp::Json children = arr();
              for (const lsp_completion::DocumentSymbol& child : symbol.children) {
                children.array.push_back(toJson(child));
              }
              node.set("children", std::move(children));
              return node;
            };
        lsp::Json result = arr();
        for (const lsp_completion::DocumentSymbol& symbol : symbols) {
          result.array.push_back(toJson(symbol));
        }
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/documentHighlight") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      int line = 0;
      int character = 0;
      cursorPosition(message, line, character);
      try {
        const std::vector<lsp_completion::DocumentHighlight> highlights =
            lsp_completion::documentHighlights(found->second.text, uriToPath(found->second.uri),
                                               line, character);
        lsp::Json result = arr();
        for (const lsp_completion::DocumentHighlight& highlight : highlights) {
          lsp::Json node = obj();
          node.set("range", rangeJson(highlight.range));
          node.set("kind", lsp::Json::numberValue(highlight.kind));
          result.array.push_back(std::move(node));
        }
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/references") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      int line = 0;
      int character = 0;
      cursorPosition(message, line, character);
      bool includeDeclaration = true;
      const lsp::Json* params = paramsOf(message);
      const lsp::Json* context = params != nullptr ? params->find("context") : nullptr;
      if (context != nullptr) {
        const lsp::Json* include = context->find("includeDeclaration");
        if (include != nullptr && include->type == lsp::Json::Type::Bool)
          includeDeclaration = include->boolean;
      }
      try {
        const lsp_project::ReferencesResult locations =
            lsp_project::references(found->second.text, uriToPath(found->second.uri), argv[0], line,
                                    character, includeDeclaration);
        if (!locations.valid) {
          sendResult(*id, lsp::Json::nullValue());
          continue;
        }
        lsp::Json result = arr();
        for (const lsp_project::RenameEdit& edit : locations.edits) {
          lsp::Json location = obj();
          location.set("uri", str(pathToUri(edit.file)));
          location.set("range", rangeJson(edit.range));
          result.array.push_back(std::move(location));
        }
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/prepareRename") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, lsp::Json::nullValue());
        continue;
      }
      int line = 0;
      int character = 0;
      cursorPosition(message, line, character);
      try {
        const lsp_project::RenameTarget target = lsp_project::prepareRename(
            found->second.text, uriToPath(found->second.uri), argv[0], line, character);
        if (!target.valid) {
          sendResult(*id, lsp::Json::nullValue());
          continue;
        }
        lsp::Json result = obj();
        result.set("range", rangeJson(target.range));
        result.set("placeholder", str(target.placeholder));
        sendResult(*id, result);
      } catch (const std::exception&) {
        sendResult(*id, lsp::Json::nullValue());
      }
      continue;
    }

    if (name == "textDocument/rename") {
      if (id == nullptr) continue;
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      const lsp::Json* params = paramsOf(message);
      const lsp::Json* newName = params != nullptr ? params->find("newName") : nullptr;
      if (uri == nullptr || !uri->isString() || newName == nullptr || !newName->isString()) {
        sendError(*id, -32602, "Invalid rename parameters");
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendError(*id, -32602, "The document is not open");
        continue;
      }
      int line = 0;
      int character = 0;
      cursorPosition(message, line, character);
      try {
        const lsp_project::RenameResult result =
            lsp_project::rename(found->second.text, uriToPath(found->second.uri), argv[0], line,
                                character, newName->string);
        if (!result.valid) {
          sendError(*id, -32602, result.error.empty() ? "cannot rename this symbol" : result.error);
          continue;
        }
        lsp::Json changes = obj();
        for (const lsp_project::RenameEdit& location : result.edits) {
          const std::string targetUri = pathToUri(location.file);
          const lsp::Json* existing = changes.find(targetUri);
          lsp::Json edits = existing != nullptr && existing->isArray() ? *existing : arr();
          lsp::Json edit = obj();
          edit.set("range", rangeJson(location.range));
          edit.set("newText", str(newName->string));
          edits.array.push_back(std::move(edit));
          changes.set(targetUri, std::move(edits));
        }
        lsp::Json workspaceEdit = obj();
        workspaceEdit.set("changes", std::move(changes));
        sendResult(*id, workspaceEdit);
      } catch (const std::exception&) {
        sendError(*id, -32602, "cannot rename this symbol");
      }
      continue;
    }

    if (name == "textDocument/formatting") {
      const lsp::Json* document = textDocumentOf(message);
      const lsp::Json* uri = document != nullptr ? document->find("uri") : nullptr;
      if (id == nullptr) continue;
      if (uri == nullptr || !uri->isString()) {
        sendResult(*id, arr());
        continue;
      }
      auto found = documents.find(uri->string);
      if (found == documents.end()) {
        sendResult(*id, arr());
        continue;
      }
      lsp::Json edits = arr();
      try {
        const std::string formatted = oskel_fmt::formatSource(found->second.text);
        if (formatted != found->second.text) {
          lsp::Json edit = obj();
          edit.set("range", fullRange(found->second.text));
          edit.set("newText", str(formatted));
          edits.array.push_back(std::move(edit));
        }
      } catch (const CompileError&) {
        // A buffer that does not lex is left alone; the diagnostics already
        // explain why.
      }
      sendResult(*id, edits);
      continue;
    }

    if (id != nullptr) sendError(*id, -32601, "Method not found: " + name);
  }

  return 0;
}
