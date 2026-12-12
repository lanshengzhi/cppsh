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
  int32_t number_of_lines = 0;  // 0 => unlimited
  EllipsizeMode ellipsize_mode = EllipsizeMode::Tail;

  bool operator==(const AttributedText&) const = default;

  [[nodiscard]] bool metrics_equal(const AttributedText& other) const noexcept {
    if (align != other.align || number_of_lines != other.number_of_lines ||
        ellipsize_mode != other.ellipsize_mode || spans.size() != other.spans.size()) {
      return false;
    }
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
  Points width = 0.0f;    // Advance width of this run in points
  Points line_y = 0.0f;   // Top of line logical rect in points
  Points line_height = 0.0f;
  Points underline_y = 0.0f;
  Points underline_thickness = 1.0f;
  Points strikethrough_y = 0.0f;
  Points strikethrough_thickness = 1.0f;
  Color color = Color::black();
  Color background_color = Color::transparent();
  TextDecorationLine decoration = TextDecorationLine::None;
  uint32_t span_index = 0;
  bool has_visible_glyphs = true;
  std::vector<GlyphInfo> glyphs;

  bool operator==(const GlyphRun&) const = default;
};

// UTF-8 byte offset range [start, end) inside PreparedText's plain_text().
struct TextRange {
  uint32_t start = 0;
  uint32_t end = 0;

  constexpr bool operator==(const TextRange&) const = default;
  [[nodiscard]] constexpr bool empty() const noexcept { return start >= end; }
};

// Positioned grapheme cluster on a shaped line for zero-reshape hit-testing & selection rects.
struct TextCluster {
  uint32_t byte_start = 0;  // Inclusive UTF-8 byte offset in plain_text()
  uint32_t byte_end = 0;    // Exclusive UTF-8 byte offset in plain_text()
  Points x = 0.0f;          // Left edge in layout points
  Points width = 0.0f;      // Advance width in layout points
  bool is_rtl = false;

  constexpr bool operator==(const TextCluster&) const = default;
};

// Logical geometry & cluster slice for a single wrapped line inside PreparedText.
struct TextLine {
  uint32_t byte_start = 0;
  uint32_t byte_end = 0;
  Points x = 0.0f;
  Points y = 0.0f;
  Points width = 0.0f;
  Points height = 0.0f;
  uint32_t cluster_start = 0;
  uint32_t cluster_count = 0;

  constexpr bool operator==(const TextLine&) const = default;
};

// Immutable text payload handed to the platform in MountItem::SetTextLayout.
struct PreparedText {
  AttributedText content;
  Points wrap_width = 0.0f;  // 0 means unconstrained / single-line natural width
  Size measured_size;
  std::vector<GlyphRun> runs;
  std::vector<TextLine> lines;
  std::vector<TextCluster> clusters;
  uint32_t text_byte_len = 0;
  uint32_t line_count = 0;
  bool is_truncated = false;
  bool has_shaped_runs = false;

  bool operator==(const PreparedText&) const = default;

  // Caret-boundary hit-test: maps local (x, y) to nearest UTF-8 character boundary byte offset.
  [[nodiscard]] uint32_t hit_test(Points x, Points y) const noexcept;

  // Character-box hit-test: maps local (x, y) to the start byte offset of the character under (x, y).
  [[nodiscard]] uint32_t hit_test_char(Points x, Points y) const noexcept;

  // Expands byte_offset to its enclosing word (or contiguous whitespace/punctuation) UTF-8 range.
  [[nodiscard]] TextRange word_range(uint32_t byte_offset) const noexcept;

  // Expands byte_offset to its enclosing wrapped line UTF-8 byte range.
  [[nodiscard]] TextRange line_range(uint32_t byte_offset) const noexcept;

  // Computes visual selection highlight rectangles (merged per line) for [start_byte, end_byte).
  [[nodiscard]] std::vector<Bounds> selection_rects(uint32_t start_byte, uint32_t end_byte) const;

  // Extracts UTF-8 substring for [start_byte, end_byte), clamped safely to UTF-8 boundaries.
  [[nodiscard]] std::string slice_text(uint32_t start_byte, uint32_t end_byte) const;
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

  // Fast path: produce a recolored/re-decorated PreparedText without re-shaping glyphs when only
  // visual text properties (color, inline backgroundColor, textDecorationLine) changed.
  [[nodiscard]] virtual std::shared_ptr<const PreparedText> recolor(
      const std::shared_ptr<const PreparedText>& prev,
      const AttributedText& text) {
    if (!prev) return nullptr;
    auto next = std::make_shared<PreparedText>(*prev);
    next->content = text;
    if (next->has_shaped_runs) {
      for (auto& run : next->runs) {
        if (run.span_index < text.spans.size()) {
          const auto& st = text.spans[run.span_index].style;
          run.color = st.color;
          run.background_color = st.background_color;
          run.decoration = st.text_decoration_line;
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
  [[nodiscard]] Size measure(const AttributedText& text, Points max_width) override;
  [[nodiscard]] std::shared_ptr<const PreparedText> layout(const AttributedText& text,
                                                           Points width,
                                                           Points height) override;
};

}  // namespace cppsh
