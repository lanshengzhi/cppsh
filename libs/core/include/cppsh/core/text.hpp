#pragma once

#include "cppsh/core/style.hpp"
#include "cppsh/core/types.hpp"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace cppsh {

struct TextSpan {
  std::string text;
  TextStyle style;

  bool operator==(const TextSpan&) const = default;
};

struct AttributedText {
  std::vector<TextSpan> spans;
  TextAlign align = TextAlign::Left;

  bool operator==(const AttributedText&) const = default;

  [[nodiscard]] bool empty() const noexcept {
    for (const auto& s : spans) {
      if (!s.text.empty()) return false;
    }
    return true;
  }

  [[nodiscard]] std::string plain_text() const {
    std::string out;
    for (const auto& s : spans) {
      out += s.text;
    }
    return out;
  }
};

// Immutable text payload handed to the platform in MountItem::SetTextLayout.
struct PreparedText {
  AttributedText content;
  Points wrap_width = 0.0f;  // 0 means unconstrained / single-line natural width
  Size measured_size;

  bool operator==(const PreparedText&) const = default;
};

// Platform-supplied text measurement engine (runs exclusively on the Engine thread).
class TextEngine {
 public:
  virtual ~TextEngine() = default;

  // Measure attributed text given an optional max_width (<= 0 or NaN means unconstrained).
  [[nodiscard]] virtual Size measure(const AttributedText& text, Points max_width) = 0;

  // Produce an immutable PreparedText for final layout dimensions.
  [[nodiscard]] virtual std::shared_ptr<const PreparedText> layout(const AttributedText& text,
                                                                   Points width,
                                                                   Points height) {
    auto prepared = std::make_shared<PreparedText>();
    prepared->content = text;
    prepared->wrap_width = width;
    prepared->measured_size = Size{width, height};
    return prepared;
  }
};

// Deterministic fixed-metric text engine for headless unit/integration tests.
class FallbackTextEngine final : public TextEngine {
 public:
  [[nodiscard]] Size measure(const AttributedText& text, Points max_width) override {
    if (text.empty()) {
      return Size{0.0f, 0.0f};
    }

    Points total_width = 0.0f;
    Points max_font = 16.0f;
    for (const auto& span : text.spans) {
      max_font = std::max(max_font, span.style.font_size);
      // Approximate UTF-8 codepoint count * 0.6 * font_size
      size_t chars = 0;
      for (unsigned char c : span.text) {
        if ((c & 0xC0) != 0x80) ++chars;
      }
      total_width += static_cast<Points>(chars) * span.style.font_size * 0.6f;
    }

    Points line_h = std::ceil(max_font * 1.25f);
    if (max_width > 0.0f && std::isfinite(max_width) && total_width > max_width) {
      float lines = std::ceil(total_width / max_width);
      return Size{max_width, lines * line_h};
    }
    return Size{std::ceil(total_width), line_h};
  }
};

}  // namespace cppsh
