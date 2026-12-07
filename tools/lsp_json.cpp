#include "lsp_json.h"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace lsp {

Json Json::nullValue() { return Json{}; }

Json Json::boolValue(bool value) {
  Json json;
  json.type = Type::Bool;
  json.boolean = value;
  return json;
}

Json Json::numberValue(long long value) {
  Json json;
  json.type = Type::Number;
  json.integer = true;
  json.intValue = value;
  json.number = static_cast<double>(value);
  return json;
}

Json Json::stringValue(std::string value) {
  Json json;
  json.type = Type::String;
  json.string = std::move(value);
  return json;
}

Json Json::arrayValue() {
  Json json;
  json.type = Type::Array;
  return json;
}

Json Json::objectValue() {
  Json json;
  json.type = Type::Object;
  return json;
}

const Json* Json::find(const std::string& key) const {
  if (type != Type::Object) return nullptr;
  for (const auto& entry : object) {
    if (entry.first == key) return &entry.second;
  }
  return nullptr;
}

Json& Json::set(const std::string& key, Json value) {
  if (type != Type::Object) {
    type = Type::Object;
    object.clear();
  }
  for (auto& entry : object) {
    if (entry.first == key) {
      entry.second = std::move(value);
      return entry.second;
    }
  }
  object.emplace_back(key, std::move(value));
  return object.back().second;
}

const Json* Json::at(size_t index) const {
  if (type != Type::Array || index >= array.size()) return nullptr;
  return &array[index];
}

namespace {

void appendUtf8(unsigned int codePoint, std::string& out) {
  if (codePoint < 0x80) {
    out += static_cast<char>(codePoint);
  } else if (codePoint < 0x800) {
    out += static_cast<char>(0xC0 | (codePoint >> 6));
    out += static_cast<char>(0x80 | (codePoint & 0x3F));
  } else if (codePoint < 0x10000) {
    out += static_cast<char>(0xE0 | (codePoint >> 12));
    out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (codePoint & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (codePoint >> 18));
    out += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (codePoint & 0x3F));
  }
}

class Parser {
 public:
  explicit Parser(const std::string& text) : text_(text) {}

  bool parse(Json& out, std::string& error) {
    skip();
    if (!value(out, error)) return false;
    skip();
    if (pos_ != text_.size()) return fail("trailing characters", error);
    return true;
  }

 private:
  const std::string& text_;
  size_t pos_ = 0;
  int depth_ = 0;

  bool fail(const std::string& message, std::string& error) {
    error = message + " at byte " + std::to_string(pos_);
    return false;
  }

  void skip() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool literal(const char* word, std::string& error) {
    const size_t length = std::char_traits<char>::length(word);
    if (text_.compare(pos_, length, word) != 0) return fail("invalid literal", error);
    pos_ += length;
    return true;
  }

  bool value(Json& out, std::string& error) {
    if (pos_ >= text_.size()) return fail("unexpected end of input", error);
    if (++depth_ > 256) return fail("nesting is too deep", error);
    const char c = text_[pos_];
    bool ok = true;
    switch (c) {
      case '{':
        ok = objectValue(out, error);
        break;
      case '[':
        ok = arrayValue(out, error);
        break;
      case '"': {
        std::string text;
        ok = string(text, error);
        if (ok) out = Json::stringValue(std::move(text));
        break;
      }
      case 't':
        ok = literal("true", error);
        if (ok) out = Json::boolValue(true);
        break;
      case 'f':
        ok = literal("false", error);
        if (ok) out = Json::boolValue(false);
        break;
      case 'n':
        ok = literal("null", error);
        if (ok) out = Json::nullValue();
        break;
      default:
        if (c == '-' || (c >= '0' && c <= '9')) {
          ok = number(out, error);
        } else {
          ok = fail("unexpected character", error);
        }
        break;
    }
    --depth_;
    return ok;
  }

  bool objectValue(Json& out, std::string& error) {
    ++pos_;  // '{'
    skip();
    out = Json::objectValue();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return true;
    }
    while (true) {
      skip();
      if (pos_ >= text_.size() || text_[pos_] != '"') {
        return fail("expected an object key", error);
      }
      std::string key;
      if (!string(key, error)) return false;
      skip();
      if (pos_ >= text_.size() || text_[pos_] != ':') return fail("expected ':'", error);
      ++pos_;
      skip();
      Json member;
      if (!value(member, error)) return false;
      out.set(key, std::move(member));
      skip();
      if (pos_ >= text_.size()) return fail("unterminated object", error);
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == '}') {
        ++pos_;
        return true;
      }
      return fail("expected ',' or '}'", error);
    }
  }

  bool arrayValue(Json& out, std::string& error) {
    ++pos_;  // '['
    skip();
    out = Json::arrayValue();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (true) {
      skip();
      Json element;
      if (!value(element, error)) return false;
      out.array.push_back(std::move(element));
      skip();
      if (pos_ >= text_.size()) return fail("unterminated array", error);
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == ']') {
        ++pos_;
        return true;
      }
      return fail("expected ',' or ']'", error);
    }
  }

  bool hex4(unsigned int& value, std::string& error) {
    if (pos_ + 4 > text_.size()) return fail("truncated '\\u' escape", error);
    value = 0;
    for (int index = 0; index < 4; ++index) {
      const char c = text_[pos_ + static_cast<size_t>(index)];
      unsigned int digit = 0;
      if (c >= '0' && c <= '9') {
        digit = static_cast<unsigned int>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        digit = static_cast<unsigned int>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        digit = static_cast<unsigned int>(c - 'A' + 10);
      } else {
        return fail("invalid '\\u' escape", error);
      }
      value = (value << 4) | digit;
    }
    pos_ += 4;
    return true;
  }

  bool string(std::string& out, std::string& error) {
    ++pos_;  // opening quote
    while (true) {
      if (pos_ >= text_.size()) return fail("unterminated string", error);
      const unsigned char c = static_cast<unsigned char>(text_[pos_]);
      if (c == '"') {
        ++pos_;
        return true;
      }
      if (c < 0x20) return fail("unescaped control character in a string", error);
      if (c != '\\') {
        out += static_cast<char>(c);
        ++pos_;
        continue;
      }
      ++pos_;  // backslash
      if (pos_ >= text_.size()) return fail("unterminated escape", error);
      const char escape = text_[pos_++];
      switch (escape) {
        case '"':
          out += '"';
          break;
        case '\\':
          out += '\\';
          break;
        case '/':
          out += '/';
          break;
        case 'b':
          out += '\b';
          break;
        case 'f':
          out += '\f';
          break;
        case 'n':
          out += '\n';
          break;
        case 'r':
          out += '\r';
          break;
        case 't':
          out += '\t';
          break;
        case 'u': {
          unsigned int code = 0;
          if (!hex4(code, error)) return false;
          if (code >= 0xD800 && code <= 0xDBFF) {
            if (pos_ + 1 >= text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
              return fail("high surrogate without a low surrogate", error);
            }
            pos_ += 2;
            unsigned int low = 0;
            if (!hex4(low, error)) return false;
            if (low < 0xDC00 || low > 0xDFFF) {
              return fail("invalid low surrogate", error);
            }
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
          } else if (code >= 0xDC00 && code <= 0xDFFF) {
            return fail("lone low surrogate", error);
          }
          appendUtf8(code, out);
          break;
        }
        default:
          return fail("invalid escape", error);
      }
    }
  }

  bool number(Json& out, std::string& error) {
    const size_t start = pos_;
    if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
    if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
      return fail("expected a digit", error);
    }
    if (text_[pos_] == '0') {
      ++pos_;
    } else {
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
    }
    bool isInteger = true;
    if (pos_ < text_.size() && text_[pos_] == '.') {
      isInteger = false;
      ++pos_;
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return fail("expected a digit after '.'", error);
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      isInteger = false;
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
      if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') {
        return fail("expected a digit in the exponent", error);
      }
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
    }

    const std::string text = text_.substr(start, pos_ - start);
    if (isInteger) {
      errno = 0;
      char* end = nullptr;
      const long long value = std::strtoll(text.c_str(), &end, 10);
      if (errno == ERANGE || end == nullptr || *end != '\0') {
        return fail("integer out of range", error);
      }
      out = Json::numberValue(value);
      return true;
    }
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (errno == ERANGE || end == nullptr || *end != '\0' || !std::isfinite(value)) {
      return fail("number out of range", error);
    }
    out = Json::nullValue();
    out.type = Json::Type::Number;
    out.number = value;
    return true;
  }
};

void writeString(const std::string& text, std::string& out) {
  out += '"';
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
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned int>(c));
          out += buffer;
        } else {
          out += static_cast<char>(c);
        }
        break;
    }
  }
  out += '"';
}

void writeValue(const Json& value, std::string& out) {
  switch (value.type) {
    case Json::Type::Null:
      out += "null";
      break;
    case Json::Type::Bool:
      out += value.boolean ? "true" : "false";
      break;
    case Json::Type::Number:
      if (value.integer) {
        out += std::to_string(value.intValue);
      } else {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value.number);
        if (result.ec == std::errc()) {
          out.append(buffer, result.ptr);
        } else {
          out += std::to_string(value.number);
        }
      }
      break;
    case Json::Type::String:
      writeString(value.string, out);
      break;
    case Json::Type::Array: {
      out += '[';
      for (size_t index = 0; index < value.array.size(); ++index) {
        if (index != 0) out += ',';
        writeValue(value.array[index], out);
      }
      out += ']';
      break;
    }
    case Json::Type::Object: {
      out += '{';
      for (size_t index = 0; index < value.object.size(); ++index) {
        if (index != 0) out += ',';
        writeString(value.object[index].first, out);
        out += ':';
        writeValue(value.object[index].second, out);
      }
      out += '}';
      break;
    }
  }
}

}  // namespace

bool parseJson(const std::string& text, Json& out, std::string& error) {
  Parser parser(text);
  return parser.parse(out, error);
}

std::string writeJson(const Json& value) {
  std::string out;
  writeValue(value, out);
  return out;
}

}  // namespace lsp
