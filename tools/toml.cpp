#include "toml.h"

#include <cctype>
#include <exception>
#include <map>
#include <string>
#include <vector>

namespace toml {

namespace {

class TomlParser {
 public:
  TomlParser(const std::string& source, std::string& error) : source_(source), error_(error) {}

  bool parse(TomlDocument& document) {
    std::map<std::string, TomlValue>* current = &document.values;
    while (true) {
      skipWhitespaceAndComments();
      if (atEnd()) break;
      if (peek() == '[') {
        if (!parseSection(document.values, current)) return false;
      } else {
        if (!parseKeyValue(*current)) return false;
      }
      skipHorizontalWhitespace();
      if (!atEnd() && peek() == '#') {
        while (!atEnd() && peek() != '\n') advance();
      }
      if (!atEnd() && peek() != '\n' && peek() != '\r') {
        return fail("expected a newline after the value");
      }
    }
    return true;
  }

 private:
  bool parseSection(std::map<std::string, TomlValue>& root,
                    std::map<std::string, TomlValue>*& current) {
    advance();  // '['
    skipHorizontalWhitespace();
    std::vector<std::string> parts;
    while (true) {
      std::string key;
      if (!parseKey(key)) return false;
      parts.push_back(key);
      skipHorizontalWhitespace();
      if (!atEnd() && peek() == '.') {
        advance();
        skipHorizontalWhitespace();
        continue;
      }
      break;
    }
    if (atEnd() || peek() != ']') return fail("expected ']' after the section name");
    advance();
    std::map<std::string, TomlValue>* table = &root;
    for (const std::string& part : parts) {
      auto it = table->find(part);
      if (it == table->end()) {
        TomlValue value;
        value.type = TomlValue::Type::Table;
        it = table->emplace(part, std::move(value)).first;
      } else if (!it->second.isTable()) {
        return fail("'" + part + "' is already defined as a value");
      }
      table = &it->second.table;
    }
    current = table;
    return true;
  }

  bool parseKeyValue(std::map<std::string, TomlValue>& table) {
    std::string key;
    if (!parseKey(key)) return false;
    skipHorizontalWhitespace();
    if (atEnd() || peek() != '=') return fail("expected '=' after the key");
    advance();
    skipHorizontalWhitespace();
    TomlValue value;
    if (!parseValue(value)) return false;
    if (table.count(key) != 0) return fail("duplicate key '" + key + "'");
    table.emplace(key, std::move(value));
    return true;
  }

  bool parseKey(std::string& key) {
    if (atEnd()) return fail("expected a key");
    if (peek() == '"') {
      TomlValue value;
      if (!parseString(value)) return false;
      key = value.text;
      return true;
    }
    size_t start = pos_;
    while (!atEnd()) {
      char c = peek();
      if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-') {
        advance();
      } else {
        break;
      }
    }
    if (pos_ == start) return fail("expected a key");
    key = source_.substr(start, pos_ - start);
    return true;
  }

  bool parseValue(TomlValue& value) {
    if (atEnd()) return fail("expected a value");
    char c = peek();
    if (c == '"') return parseString(value);
    if (c == '[') return parseArray(value);
    if (c == '{') return parseInlineTable(value);
    if (c == 't' || c == 'f') {
      if (source_.compare(pos_, 4, "true") == 0) {
        for (int i = 0; i < 4; ++i) advance();
        value.type = TomlValue::Type::Boolean;
        value.boolean = true;
        return true;
      }
      if (source_.compare(pos_, 5, "false") == 0) {
        for (int i = 0; i < 5; ++i) advance();
        value.type = TomlValue::Type::Boolean;
        value.boolean = false;
        return true;
      }
      return fail("expected 'true' or 'false'");
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c)) != 0) {
      return parseInteger(value);
    }
    return fail("unsupported value");
  }

  bool parseString(TomlValue& value) {
    advance();  // opening quote
    std::string out;
    while (!atEnd()) {
      char c = advance();
      if (c == '"') {
        value.type = TomlValue::Type::String;
        value.text = out;
        return true;
      }
      if (c == '\n') return fail("unterminated string");
      if (c == '\\') {
        if (atEnd()) return fail("unterminated escape");
        char escaped = advance();
        switch (escaped) {
          case '"':
            out += '"';
            break;
          case '\\':
            out += '\\';
            break;
          case 'n':
            out += '\n';
            break;
          case 't':
            out += '\t';
            break;
          case 'r':
            out += '\r';
            break;
          case 'b':
            out += '\b';
            break;
          case 'f':
            out += '\f';
            break;
          default:
            return fail(std::string("unknown escape '\\") + escaped + "'");
        }
        continue;
      }
      out += c;
    }
    return fail("unterminated string");
  }

  bool parseInteger(TomlValue& value) {
    size_t start = pos_;
    if (peek() == '-') advance();
    if (atEnd() || std::isdigit(static_cast<unsigned char>(peek())) == 0) {
      return fail("expected a digit");
    }
    while (!atEnd() && std::isdigit(static_cast<unsigned char>(peek())) != 0) advance();
    std::string text = source_.substr(start, pos_ - start);
    try {
      value.integer = std::stoll(text);
    } catch (const std::exception&) {
      return fail("integer out of range");
    }
    value.type = TomlValue::Type::Integer;
    return true;
  }

  bool parseArray(TomlValue& value) {
    advance();  // '['
    value.type = TomlValue::Type::Array;
    skipWhitespaceAndComments();
    if (!atEnd() && peek() == ']') {
      advance();
      return true;
    }
    while (true) {
      skipWhitespaceAndComments();
      TomlValue element;
      if (!parseValue(element)) return false;
      value.array.push_back(std::move(element));
      skipWhitespaceAndComments();
      if (!atEnd() && peek() == ',') {
        advance();
        skipWhitespaceAndComments();
        if (!atEnd() && peek() == ']') {
          advance();
          return true;
        }
        continue;
      }
      if (!atEnd() && peek() == ']') {
        advance();
        return true;
      }
      return fail("expected ',' or ']' in array");
    }
  }

  bool parseInlineTable(TomlValue& value) {
    advance();  // '{'
    value.type = TomlValue::Type::Table;
    skipWhitespaceAndComments();
    if (!atEnd() && peek() == '}') {
      advance();
      return true;
    }
    while (true) {
      skipWhitespaceAndComments();
      std::string key;
      if (!parseKey(key)) return false;
      skipHorizontalWhitespace();
      if (atEnd() || peek() != '=') return fail("expected '=' in inline table");
      advance();
      skipHorizontalWhitespace();
      TomlValue element;
      if (!parseValue(element)) return false;
      if (value.table.count(key) != 0) return fail("duplicate key '" + key + "'");
      value.table.emplace(key, std::move(element));
      skipWhitespaceAndComments();
      if (!atEnd() && peek() == ',') {
        advance();
        skipWhitespaceAndComments();
        if (!atEnd() && peek() == '}') {
          advance();
          return true;
        }
        continue;
      }
      if (!atEnd() && peek() == '}') {
        advance();
        return true;
      }
      return fail("expected ',' or '}' in inline table");
    }
  }

  void skipHorizontalWhitespace() {
    while (!atEnd()) {
      char c = peek();
      if (c == ' ' || c == '\t' || c == '\r') {
        advance();
      } else {
        break;
      }
    }
  }

  void skipWhitespaceAndComments() {
    while (!atEnd()) {
      char c = peek();
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        advance();
      } else if (c == '#') {
        while (!atEnd() && peek() != '\n') advance();
      } else {
        break;
      }
    }
  }

  bool atEnd() const { return pos_ >= source_.size(); }
  char peek() const { return pos_ < source_.size() ? source_[pos_] : '\0'; }

  char advance() {
    char c = source_[pos_++];
    if (c == '\n') {
      ++line_;
      column_ = 1;
    } else {
      ++column_;
    }
    return c;
  }

  bool fail(const std::string& message) {
    error_ = std::to_string(line_) + ":" + std::to_string(column_) + ": " + message;
    return false;
  }

  const std::string& source_;
  std::string& error_;
  size_t pos_ = 0;
  int line_ = 1;
  int column_ = 1;
};

}  // namespace

bool parseToml(const std::string& source, TomlDocument& out, std::string& error) {
  TomlParser parser(source, error);
  return parser.parse(out);
}

}  // namespace toml
