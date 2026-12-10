#include "oskel_frontend_c.h"

#include <cstdio>
#include <exception>
#include <new>
#include <string>
#include <utility>

#include "core/errors.h"
#include "frontend/check.h"
#include "frontend/format.h"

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

}  // namespace

struct oskel_frontend_result {
  std::string json;
};

extern "C" int oskel_frontend_abi_version(void) { return OSKEL_FRONTEND_C_ABI_VERSION; }

extern "C" oskel_frontend_result* oskel_frontend_check(const char* source, const char* name,
                                                       const char* argv0) {
  const std::string text = source != nullptr ? source : "";
  const std::string fileName = name != nullptr ? name : "<lsp>";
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
  return new (std::nothrow) oskel_frontend_result{std::move(json)};
}

extern "C" oskel_frontend_result* oskel_frontend_format(const char* source) {
  const std::string text = source != nullptr ? source : "";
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
  return new (std::nothrow) oskel_frontend_result{std::move(json)};
}

extern "C" const char* oskel_frontend_result_json(const oskel_frontend_result* result) {
  return result != nullptr ? result->json.c_str() : nullptr;
}

extern "C" void oskel_frontend_result_free(oskel_frontend_result* result) { delete result; }
