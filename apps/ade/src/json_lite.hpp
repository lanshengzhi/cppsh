#pragma once

// Minimal, dependency-free JSON parser/writer for the cppsh-ade host modules.
// Kept internal to apps/ade per ADR-0001 (no domain or JSON deps in cppsh core).

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cppsh::ade::json {

[[nodiscard]] inline std::string escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  static constexpr char kHex[] = "0123456789abcdef";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          out += "\\u00";
          out.push_back(kHex[(c >> 4) & 0xF]);
          out.push_back(kHex[c & 0xF]);
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  return out;
}

[[nodiscard]] inline std::string quote(std::string_view s) {
  std::string out = "\"";
  out += escape(s);
  out.push_back('"');
  return out;
}

struct Value {
  enum class Type { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string str;
  std::vector<Value> arr;
  std::vector<std::pair<std::string, Value>> obj;

  Value() = default;
  explicit Value(std::nullptr_t) : type(Type::Null) {}
  explicit Value(bool b) : type(Type::Bool), boolean(b) {}
  explicit Value(double n) : type(Type::Number), number(n) {}
  explicit Value(int64_t n) : type(Type::Number), number(static_cast<double>(n)) {}
  explicit Value(int n) : type(Type::Number), number(static_cast<double>(n)) {}
  explicit Value(std::string s) : type(Type::String), str(std::move(s)) {}
  explicit Value(std::string_view s) : type(Type::String), str(s) {}
  explicit Value(const char* s) : type(Type::String), str(s) {}

  static Value array() {
    Value v;
    v.type = Type::Array;
    return v;
  }
  static Value object() {
    Value v;
    v.type = Type::Object;
    return v;
  }

  [[nodiscard]] bool is_null() const noexcept { return type == Type::Null; }
  [[nodiscard]] bool is_bool() const noexcept { return type == Type::Bool; }
  [[nodiscard]] bool is_number() const noexcept { return type == Type::Number; }
  [[nodiscard]] bool is_string() const noexcept { return type == Type::String; }
  [[nodiscard]] bool is_array() const noexcept { return type == Type::Array; }
  [[nodiscard]] bool is_object() const noexcept { return type == Type::Object; }

  [[nodiscard]] bool as_bool(bool fallback = false) const noexcept {
    return is_bool() ? boolean : fallback;
  }
  [[nodiscard]] double as_number(double fallback = 0.0) const noexcept {
    return is_number() ? number : fallback;
  }
  [[nodiscard]] int64_t as_int(int64_t fallback = 0) const noexcept {
    return is_number() && std::isfinite(number) ? static_cast<int64_t>(number) : fallback;
  }
  [[nodiscard]] std::string_view as_string(std::string_view fallback = {}) const noexcept {
    return is_string() ? std::string_view(str) : fallback;
  }

  [[nodiscard]] const Value* find(std::string_view key) const noexcept {
    if (!is_object()) return nullptr;
    for (const auto& [k, v] : obj) {
      if (k == key) return &v;
    }
    return nullptr;
  }

  Value& operator[](std::string_view key) {
    if (!is_object()) {
      type = Type::Object;
      obj.clear();
    }
    for (auto& [k, v] : obj) {
      if (k == key) return v;
    }
    obj.emplace_back(std::string(key), Value{});
    return obj.back().second;
  }

  void push(Value v) {
    if (!is_array()) {
      type = Type::Array;
      arr.clear();
    }
    arr.push_back(std::move(v));
  }

  [[nodiscard]] std::string dump() const {
    std::string out;
    dump_into(out);
    return out;
  }

  void dump_into(std::string& out) const {
    switch (type) {
      case Type::Null: out += "null"; break;
      case Type::Bool: out += boolean ? "true" : "false"; break;
      case Type::Number: {
        if (!std::isfinite(number)) {
          out += "null";
        } else if (number == static_cast<double>(static_cast<int64_t>(number))) {
          out += std::to_string(static_cast<int64_t>(number));
        } else {
          char buf[32];
          auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), number);
          if (ec == std::errc{}) {
            out.append(buf, static_cast<size_t>(ptr - buf));
          } else {
            out += "0";
          }
        }
        break;
      }
      case Type::String: out += quote(str); break;
      case Type::Array:
        out.push_back('[');
        for (size_t i = 0; i < arr.size(); ++i) {
          if (i > 0) out.push_back(',');
          arr[i].dump_into(out);
        }
        out.push_back(']');
        break;
      case Type::Object:
        out.push_back('{');
        for (size_t i = 0; i < obj.size(); ++i) {
          if (i > 0) out.push_back(',');
          out += quote(obj[i].first);
          out.push_back(':');
          obj[i].second.dump_into(out);
        }
        out.push_back('}');
        break;
    }
  }
};

namespace detail {

inline void append_utf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

class Parser {
 public:
  explicit Parser(std::string_view src) : src_(src) {}

  bool parse(Value& out, std::string* err) {
    skip_ws();
    if (!parse_value(out, 0)) {
      if (err) *err = error_.empty() ? "invalid JSON" : error_;
      return false;
    }
    skip_ws();
    if (pos_ != src_.size()) {
      fail("trailing characters after JSON value");
      if (err) *err = error_;
      return false;
    }
    return true;
  }

 private:
  std::string_view src_;
  size_t pos_ = 0;
  std::string error_;

  bool fail(const char* msg) {
    if (error_.empty()) {
      error_ = std::string(msg) + " at byte " + std::to_string(pos_);
    }
    return false;
  }

  void skip_ws() {
    while (pos_ < src_.size()) {
      char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool consume(std::string_view lit) {
    if (src_.substr(pos_, lit.size()) == lit) {
      pos_ += lit.size();
      return true;
    }
    return false;
  }

  static int hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  bool read_u4(uint32_t& out) {
    if (pos_ + 4 > src_.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      int d = hex_digit(src_[pos_++]);
      if (d < 0) return false;
      out = (out << 4) | static_cast<uint32_t>(d);
    }
    return true;
  }

  bool parse_string(std::string& out) {
    if (pos_ >= src_.size() || src_[pos_] != '"') return fail("expected string");
    ++pos_;
    out.clear();
    while (pos_ < src_.size()) {
      unsigned char c = static_cast<unsigned char>(src_[pos_++]);
      if (c == '"') return true;
      if (c < 0x20) return fail("unescaped control character in string");
      if (c != '\\') {
        out.push_back(static_cast<char>(c));
        continue;
      }
      if (pos_ >= src_.size()) return fail("unterminated escape");
      char esc = src_[pos_++];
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
          uint32_t cp = 0;
          if (!read_u4(cp)) return fail("invalid \\u escape");
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
              pos_ += 2;
              uint32_t low = 0;
              if (!read_u4(low) || low < 0xDC00 || low > 0xDFFF) {
                return fail("invalid surrogate pair");
              }
              cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            } else {
              return fail("unpaired high surrogate");
            }
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            return fail("unpaired low surrogate");
          }
          append_utf8(out, cp);
          break;
        }
        default: return fail("invalid escape character");
      }
    }
    return fail("unterminated string");
  }

  bool parse_number(Value& out) {
    size_t start = pos_;
    if (pos_ < src_.size() && src_[pos_] == '-') ++pos_;
    if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
      return fail("invalid number");
    }
    if (src_[pos_] == '0') {
      ++pos_;
    } else {
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }
    if (pos_ < src_.size() && src_[pos_] == '.') {
      ++pos_;
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
        return fail("invalid fraction");
      }
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }
    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
        return fail("invalid exponent");
      }
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }
    std::string_view token = src_.substr(start, pos_ - start);
    double val = 0.0;
    auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), val);
    if (ec != std::errc{} || ptr != token.data() + token.size()) {
      val = std::strtod(std::string(token).c_str(), nullptr);
    }
    out = Value(val);
    return true;
  }

  bool parse_value(Value& out, int depth) {
    if (depth > 128) return fail("JSON nesting too deep");
    skip_ws();
    if (pos_ >= src_.size()) return fail("unexpected end of JSON");
    char c = src_[pos_];
    if (c == '"') {
      std::string s;
      if (!parse_string(s)) return false;
      out = Value(std::move(s));
      return true;
    }
    if (c == '{') {
      ++pos_;
      out = Value::object();
      skip_ws();
      if (pos_ < src_.size() && src_[pos_] == '}') {
        ++pos_;
        return true;
      }
      for (;;) {
        skip_ws();
        std::string key;
        if (!parse_string(key)) return false;
        skip_ws();
        if (pos_ >= src_.size() || src_[pos_] != ':') return fail("expected ':'");
        ++pos_;
        Value val;
        if (!parse_value(val, depth + 1)) return false;
        out[key] = std::move(val);
        skip_ws();
        if (pos_ >= src_.size()) return fail("unterminated object");
        if (src_[pos_] == '}') {
          ++pos_;
          return true;
        }
        if (src_[pos_] != ',') return fail("expected ',' or '}'");
        ++pos_;
      }
    }
    if (c == '[') {
      ++pos_;
      out = Value::array();
      skip_ws();
      if (pos_ < src_.size() && src_[pos_] == ']') {
        ++pos_;
        return true;
      }
      for (;;) {
        Value elem;
        if (!parse_value(elem, depth + 1)) return false;
        out.arr.push_back(std::move(elem));
        skip_ws();
        if (pos_ >= src_.size()) return fail("unterminated array");
        if (src_[pos_] == ']') {
          ++pos_;
          return true;
        }
        if (src_[pos_] != ',') return fail("expected ',' or ']'");
        ++pos_;
      }
    }
    if (c == 't') {
      if (!consume("true")) return fail("invalid literal");
      out = Value(true);
      return true;
    }
    if (c == 'f') {
      if (!consume("false")) return fail("invalid literal");
      out = Value(false);
      return true;
    }
    if (c == 'n') {
      if (!consume("null")) return fail("invalid literal");
      out = Value(nullptr);
      return true;
    }
    return parse_number(out);
  }
};

}  // namespace detail

[[nodiscard]] inline bool parse(std::string_view src, Value& out, std::string* err = nullptr) {
  detail::Parser p(src);
  return p.parse(out, err);
}

[[nodiscard]] inline Value parse_or_null(std::string_view src) {
  Value v;
  detail::Parser p(src);
  std::string err;
  if (!p.parse(v, &err)) return Value(nullptr);
  return v;
}

}  // namespace cppsh::ade::json
