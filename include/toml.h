#pragma once

#include <map>
#include <string>
#include <vector>

// The TOML subset Oskel's own tools read: `oskelp` for `oskel.toml` and
// `oskel.lock`, `oskelint` for the `[lint]` table. `std.toml` is the Oskel
// implementation of the same format; this one stays in C++ because a tool that
// runs before a program exists cannot call the standard library.
namespace toml {

struct TomlValue {
  enum class Type { String, Integer, Boolean, Array, Table };

  Type type = Type::String;
  std::string text;
  long long integer = 0;
  bool boolean = false;
  std::vector<TomlValue> array;
  std::map<std::string, TomlValue> table;

  bool isString() const { return type == Type::String; }
  bool isInteger() const { return type == Type::Integer; }
  bool isBoolean() const { return type == Type::Boolean; }
  bool isArray() const { return type == Type::Array; }
  bool isTable() const { return type == Type::Table; }
};

struct TomlDocument {
  std::map<std::string, TomlValue> values;
};

// Parses the supported TOML subset: comments, `[a]`/`[a.b]` sections, basic
// strings with the usual escapes, integers, booleans, arrays and inline tables.
// On failure returns false and sets `error` to "<line>:<column>: message".
bool parseToml(const std::string& source, TomlDocument& out, std::string& error);

}  // namespace toml
