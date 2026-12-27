#include "core/json_min.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace orbit::json {

namespace {

constexpr int kMaxDepth = 64;

void append_utf8(std::string& out, std::uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

class Parser {
 public:
  explicit Parser(const std::string& input) : s_(input) {}

  ParseResult run() {
    skip_ws();
    Value val;
    std::string err;
    if (!parse_value(val, err, 0)) {
      return {false, Value::make_null(), err};
    }
    skip_ws();
    if (pos_ != s_.size()) {
      return {false, Value::make_null(), "Trailing characters after JSON value"};
    }
    return {true, std::move(val), ""};
  }

 private:
  const std::string& s_;
  std::size_t pos_ = 0;

  void skip_ws() {
    while (pos_ < s_.size() &&
           (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
      ++pos_;
    }
  }

  bool consume(char c) {
    if (pos_ < s_.size() && s_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  bool parse_hex4(std::uint32_t& out) {
    if (pos_ + 4 > s_.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = s_[pos_++];
      out <<= 4;
      if (ch >= '0' && ch <= '9') {
        out |= static_cast<std::uint32_t>(ch - '0');
      } else if (ch >= 'a' && ch <= 'f') {
        out |= static_cast<std::uint32_t>(10 + ch - 'a');
      } else if (ch >= 'A' && ch <= 'F') {
        out |= static_cast<std::uint32_t>(10 + ch - 'A');
      } else {
        return false;
      }
    }
    return true;
  }

  bool parse_string(std::string& out, std::string& err) {
    if (!consume('"')) {
      err = "Expected '\"'";
      return false;
    }
    out.clear();
    while (pos_ < s_.size()) {
      const unsigned char ch = static_cast<unsigned char>(s_[pos_++]);
      if (ch == '"') return true;
      if (ch < 0x20) {
        err = "Unescaped control character in JSON string";
        return false;
      }
      if (ch == '\\') {
        if (pos_ >= s_.size()) {
          err = "Unterminated escape sequence";
          return false;
        }
        const char esc = s_[pos_++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            std::uint32_t cp = 0;
            if (!parse_hex4(cp)) {
              err = "Invalid \\u escape";
              return false;
            }
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                pos_ += 2;
                std::uint32_t low = 0;
                if (!parse_hex4(low) || low < 0xDC00 || low > 0xDFFF) {
                  err = "Invalid UTF-16 surrogate pair";
                  return false;
                }
                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
              } else {
                err = "Missing UTF-16 low surrogate";
                return false;
              }
            }
            append_utf8(out, cp);
            break;
          }
          default:
            err = "Unknown escape sequence";
            return false;
        }
      } else {
        out.push_back(static_cast<char>(ch));
      }
    }
    err = "Unterminated JSON string";
    return false;
  }

  bool parse_number(double& out, std::string& err) {
    const std::size_t start = pos_;
    if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
    if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
      err = "Invalid JSON number";
      return false;
    }
    if (s_[pos_] == '0') {
      ++pos_;
    } else {
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "Invalid fractional JSON number";
        return false;
      }
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        err = "Invalid exponent in JSON number";
        return false;
      }
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    const std::string token = s_.substr(start, pos_ - start);
    char* endptr = nullptr;
    out = std::strtod(token.c_str(), &endptr);
    if (!endptr || *endptr != '\0' || !std::isfinite(out)) {
      err = "Number out of range";
      return false;
    }
    return true;
  }

  bool parse_value(Value& out, std::string& err, int depth) {
    if (depth > kMaxDepth) {
      err = "JSON nesting depth exceeded";
      return false;
    }
    skip_ws();
    if (pos_ >= s_.size()) {
      err = "Unexpected end of JSON input";
      return false;
    }
    const char ch = s_[pos_];
    if (ch == 'n' && s_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      out = Value::make_null();
      return true;
    }
    if (ch == 't' && s_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      out = Value::make_bool(true);
      return true;
    }
    if (ch == 'f' && s_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      out = Value::make_bool(false);
      return true;
    }
    if (ch == '"') {
      out = Value::make_string("");
      return parse_string(out.str_val, err);
    }
    if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
      out = Value::make_number(0.0);
      return parse_number(out.num_val, err);
    }
    if (ch == '[') {
      ++pos_;
      out = Value::make_array();
      skip_ws();
      if (consume(']')) return true;
      while (true) {
        Value elem;
        if (!parse_value(elem, err, depth + 1)) return false;
        out.arr_val.push_back(std::move(elem));
        skip_ws();
        if (consume(']')) return true;
        if (!consume(',')) {
          err = "Expected ',' or ']' in array";
          return false;
        }
      }
    }
    if (ch == '{') {
      ++pos_;
      out = Value::make_object();
      skip_ws();
      if (consume('}')) return true;
      while (true) {
        skip_ws();
        std::string key;
        if (!parse_string(key, err)) return false;
        skip_ws();
        if (!consume(':')) {
          err = "Expected ':' after object key";
          return false;
        }
        Value elem;
        if (!parse_value(elem, err, depth + 1)) return false;
        out.obj_val[std::move(key)] = std::move(elem);
        skip_ws();
        if (consume('}')) return true;
        if (!consume(',')) {
          err = "Expected ',' or '}' in object";
          return false;
        }
      }
    }
    err = "Unexpected token in JSON input";
    return false;
  }
};

}  // namespace

Value Value::make_null() { return Value{}; }
Value Value::make_bool(bool b) {
  Value v;
  v.type = Type::Bool;
  v.bool_val = b;
  return v;
}
Value Value::make_number(double n) {
  Value v;
  v.type = Type::Number;
  v.num_val = n;
  return v;
}
Value Value::make_string(std::string s) {
  Value v;
  v.type = Type::String;
  v.str_val = std::move(s);
  return v;
}
Value Value::make_array(std::vector<Value> a) {
  Value v;
  v.type = Type::Array;
  v.arr_val = std::move(a);
  return v;
}
Value Value::make_object(std::map<std::string, Value> o) {
  Value v;
  v.type = Type::Object;
  v.obj_val = std::move(o);
  return v;
}

const Value* Value::get(const std::string& key) const {
  if (type != Type::Object) return nullptr;
  const auto it = obj_val.find(key);
  return it == obj_val.end() ? nullptr : &it->second;
}

std::string Value::get_string(const std::string& key, const std::string& fallback) const {
  const Value* v = get(key);
  return (v && v->is_string()) ? v->str_val : fallback;
}

ParseResult parse(const std::string& input) {
  Parser p(input);
  return p.run();
}

std::string escape_string(const std::string& input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (unsigned char ch : input) {
    switch (ch) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (ch < 0x20) {
          char buf[7];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
          out += buf;
        } else {
          out.push_back(static_cast<char>(ch));
        }
        break;
    }
  }
  return out;
}

std::string stringify(const Value& value) {
  switch (value.type) {
    case Value::Type::Null:
      return "null";
    case Value::Type::Bool:
      return value.bool_val ? "true" : "false";
    case Value::Type::Number: {
      if (!std::isfinite(value.num_val)) return "null";
      std::ostringstream oss;
      if (std::floor(value.num_val) == value.num_val && std::fabs(value.num_val) < 1e15) {
        oss << static_cast<std::int64_t>(value.num_val);
      } else {
        oss << std::setprecision(10) << value.num_val;
      }
      return oss.str();
    }
    case Value::Type::String:
      return "\"" + escape_string(value.str_val) + "\"";
    case Value::Type::Array: {
      std::string out = "[";
      for (std::size_t i = 0; i < value.arr_val.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += stringify(value.arr_val[i]);
      }
      out.push_back(']');
      return out;
    }
    case Value::Type::Object: {
      std::string out = "{";
      bool first = true;
      for (const auto& kv : value.obj_val) {
        if (!first) out.push_back(',');
        first = false;
        out += "\"" + escape_string(kv.first) + "\":" + stringify(kv.second);
      }
      out.push_back('}');
      return out;
    }
  }
  return "null";
}

}  // namespace orbit::json
