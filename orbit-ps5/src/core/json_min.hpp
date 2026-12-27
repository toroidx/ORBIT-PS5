#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace orbit::json {

struct Value {
  enum class Type { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool bool_val = false;
  double num_val = 0.0;
  std::string str_val;
  std::vector<Value> arr_val;
  std::map<std::string, Value> obj_val;

  static Value make_null();
  static Value make_bool(bool b);
  static Value make_number(double n);
  static Value make_string(std::string s);
  static Value make_array(std::vector<Value> a = {});
  static Value make_object(std::map<std::string, Value> o = {});

  bool is_null() const { return type == Type::Null; }
  bool is_bool() const { return type == Type::Bool; }
  bool is_number() const { return type == Type::Number; }
  bool is_string() const { return type == Type::String; }
  bool is_array() const { return type == Type::Array; }
  bool is_object() const { return type == Type::Object; }

  const Value* get(const std::string& key) const;
  std::string get_string(const std::string& key, const std::string& fallback = "") const;
};

struct ParseResult {
  bool ok = false;
  Value value;
  std::string error;
};

// Strict bounded JSON parser safe for untrusted HTTP payloads.
ParseResult parse(const std::string& input);

// Safely JSON-escapes a UTF-8 string (including quotes, backslashes, and control chars).
std::string escape_string(const std::string& input);

// Serializes a Value into compact JSON text.
std::string stringify(const Value& value);

}  // namespace orbit::json
