#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace lsp {

// A small JSON value, enough for JSON-RPC: null, bool, number, string, array
// and object. Object members keep insertion order, and an integer stays an
// integer so a JSON-RPC `id` is echoed back as `1`, not `1.0`.
struct Json {
  enum class Type { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool boolean = false;
  bool integer = false;
  long long intValue = 0;
  double number = 0;
  std::string string;
  std::vector<Json> array;
  std::vector<std::pair<std::string, Json>> object;

  static Json nullValue();
  static Json boolValue(bool value);
  static Json numberValue(long long value);
  static Json stringValue(std::string value);
  static Json arrayValue();
  static Json objectValue();

  bool isNull() const { return type == Type::Null; }
  bool isObject() const { return type == Type::Object; }
  bool isArray() const { return type == Type::Array; }
  bool isString() const { return type == Type::String; }
  bool isNumber() const { return type == Type::Number; }

  // Object lookup; null when this is not an object or the key is absent.
  const Json* find(const std::string& key) const;
  // Inserts or replaces an object member.
  Json& set(const std::string& key, Json value);
  // Array element; null when out of range.
  const Json* at(size_t index) const;
};

bool parseJson(const std::string& text, Json& out, std::string& error);
std::string writeJson(const Json& value);

}  // namespace lsp
