#include "cppsh/core/types.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>

namespace cppsh {

namespace {

constexpr int hex_digit(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

std::string_view trim(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return sv;
}

}  // namespace

std::optional<Color> Color::parse(std::string_view input) noexcept {
  input = trim(input);
  if (input.empty()) return std::nullopt;

  if (input == "transparent") {
    return Color::transparent();
  }
  if (input == "black") {
    return Color::black();
  }
  if (input == "white") {
    return Color::white();
  }

  if (input.front() == '#') {
    auto hex = input.substr(1);
    auto parse_byte = [](char hi, char lo) -> int {
      int a = hex_digit(hi);
      int b = hex_digit(lo);
      if (a < 0 || b < 0) return -1;
      return (a << 4) | b;
    };

    if (hex.size() == 3 || hex.size() == 4) {
      int r = hex_digit(hex[0]);
      int g = hex_digit(hex[1]);
      int b = hex_digit(hex[2]);
      int a = (hex.size() == 4) ? hex_digit(hex[3]) : 15;
      if (r < 0 || g < 0 || b < 0 || a < 0) return std::nullopt;
      return Color{
          static_cast<float>((r << 4) | r) / 255.0f,
          static_cast<float>((g << 4) | g) / 255.0f,
          static_cast<float>((b << 4) | b) / 255.0f,
          static_cast<float>((a << 4) | a) / 255.0f,
      };
    }

    if (hex.size() == 6 || hex.size() == 8) {
      int r = parse_byte(hex[0], hex[1]);
      int g = parse_byte(hex[2], hex[3]);
      int b = parse_byte(hex[4], hex[5]);
      int a = (hex.size() == 8) ? parse_byte(hex[6], hex[7]) : 255;
      if (r < 0 || g < 0 || b < 0 || a < 0) return std::nullopt;
      return Color{
          static_cast<float>(r) / 255.0f,
          static_cast<float>(g) / 255.0f,
          static_cast<float>(b) / 255.0f,
          static_cast<float>(a) / 255.0f,
      };
    }
    return std::nullopt;
  }

  // rgb(r, g, b) or rgba(r, g, b, a)
  if (input.starts_with("rgb(") || input.starts_with("rgba(")) {
    bool has_alpha = input.starts_with("rgba(");
    auto open = input.find('(');
    auto close = input.rfind(')');
    if (open == std::string_view::npos || close == std::string_view::npos || close <= open + 1) {
      return std::nullopt;
    }
    float vals[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::string_view body = input.substr(open + 1, close - open - 1);
    int count = 0;
    while (!body.empty() && count < 4) {
      auto comma = body.find(',');
      std::string_view part = (comma == std::string_view::npos) ? body : body.substr(0, comma);
      part = trim(part);
      float v = 0.0f;
      auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), v);
      if (ec != std::errc{} || ptr != part.data() + part.size()) {
        return std::nullopt;
      }
      vals[count++] = v;
      if (comma == std::string_view::npos) break;
      body.remove_prefix(comma + 1);
    }
    if ((!has_alpha && count != 3) || (has_alpha && count != 4)) {
      return std::nullopt;
    }
    return Color{
        std::clamp(vals[0] / 255.0f, 0.0f, 1.0f),
        std::clamp(vals[1] / 255.0f, 0.0f, 1.0f),
        std::clamp(vals[2] / 255.0f, 0.0f, 1.0f),
        std::clamp(vals[3], 0.0f, 1.0f),
    };
  }

  return std::nullopt;
}

}  // namespace cppsh
