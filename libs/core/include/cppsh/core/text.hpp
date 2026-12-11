#pragma once

#include "cppsh/core/style.hpp"
#include "cppsh/core/types.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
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

  [[nodiscard]] bool metrics_equal(const AttributedText& other) const noexcept {
    if (align != other.align || spans.size() != other.spans.size()) return false;
    for (size_t i = 0; i < spans.size(); ++i) {
      if (spans[i].text != other.spans[i].text ||
          !spans[i].style.metrics_equal(other.spans[i].style)) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] bool empty() const noexcept {
    for (const auto& s : spans) {
      if (!s.text.empty()) return false;
    }
    return true;
  }

  [[nodiscard]] std::string plain_text() const {
    std::string out;
    size_t total = 0;
    for (const auto& s : spans) total += s.text.size();
    out.reserve(total);
    for (const auto& s : spans) {
      out += s.text;
    }
    return out;
  }
};

// Plain-data glyph positioned by the Engine thread (Pango units for offsets/widths).
struct GlyphInfo {
  uint32_t glyph = 0;
  int32_t x_offset = 0;
  int32_t y_offset = 0;
  int32_t width = 0;
  uint32_t span_index = 0;  // Index into AttributedText::spans for O(1) color rebinding
  bool is_cluster_start = false;
  bool is_color = false;

  constexpr bool operator==(const GlyphInfo&) const = default;
};

// Pre-shaped run handed to the GTK main thread for zero-layout GskTextNode rendering.
struct GlyphRun {
  std::string font_desc;  // PangoFontDescription string (resolved via main-thread font cache)
  Points x = 0.0f;        // Baseline origin X in points
  Points y = 0.0f;        // Baseline origin Y in points
  Color color = Color::black();
  uint32_t span_index = 0;
  std::vector<GlyphInfo> glyphs;

  bool operator==(const GlyphRun&) const = default;
};

// Immutable text payload handed to the platform in MountItem::SetTextLayout.
struct PreparedText {
  AttributedText content;
  Points wrap_width = 0.0f;  // 0 means unconstrained / single-line natural width
  Size measured_size;
  std::vector<GlyphRun> runs;
  bool has_shaped_runs = false;

  bool operator==(const PreparedText&) const = default;
};

// Platform-supplied text measurement & shaping engine (runs exclusively on the Engine thread).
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

  // Fast path: produce a recolored PreparedText without re-shaping glyphs when only colors changed.
  [[nodiscard]] virtual std::shared_ptr<const PreparedText> recolor(
      const std::shared_ptr<const PreparedText>& prev,
      const AttributedText& text) {
    if (!prev) return nullptr;
    auto next = std::make_shared<PreparedText>(*prev);
    next->content = text;
    if (next->has_shaped_runs) {
      for (auto& run : next->runs) {
        if (run.span_index < text.spans.size()) {
          run.color = text.spans[run.span_index].style.color;
        }
      }
    }
    return next;
  }

  // Optional notification when display scale changes (for fractional HiDPI resolution).
  virtual void set_scale_factor(float /*scale*/) {}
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
    std::optional<Points> explicit_lh;
    for (const auto& span : text.spans) {
      max_font = std::max(max_font, span.style.font_size);
      if (span.style.line_height.has_value()) {
        explicit_lh = explicit_lh.has_value()
                          ? std::max(*explicit_lh, *span.style.line_height)
                          : *span.style.line_height;
      }
      size_t chars = 0;
      for (unsigned char c : span.text) {
        if ((c & 0xC0) != 0x80) ++chars;
      }
      total_width += static_cast<Points>(chars) * span.style.font_size * 0.6f;
    }

    Points line_h = explicit_lh.value_or(std::ceil(max_font * 1.25f));
    if (max_width > 0.0f && std::isfinite(max_width) && total_width > max_width) {
      float lines = std::ceil(total_width / max_width);
      return Size{max_width, lines * line_h};
    }
    return Size{std::ceil(total_width), line_h};
  }
};

}  // namespace cppsh
