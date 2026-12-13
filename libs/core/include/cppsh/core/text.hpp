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
  NodeId owner_element = kInvalidNodeId;

  bool operator==(const TextSpan&) const = default;
};

// Maps a UTF-8 byte range of a shaped paragraph back to its originating <Text>/<Span> element.
struct TextSpanRange {
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;
  NodeId owner_element = kInvalidNodeId;

  bool operator==(const TextSpanRange&) const = default;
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
  Points bg_padding_x = 0.0f;
  Points bg_radius = 0.0f;
  TextDecorationLine decoration = TextDecorationLine::None;
  uint32_t span_index = 0;
  bool has_visible_glyphs = true;
  std::vector<GlyphInfo> glyphs;

  bool operator==(const GlyphRun&) const = default;
};

// Caret stop on a visual line (UTF-8 byte offset -> layout-local visual X).
struct CaretStop {
  uint32_t byte_offset = 0;
  Points x = 0.0f;

  constexpr bool operator==(const CaretStop&) const = default;
};

// Visual line geometry extracted on the Engine thread for editable text / hit-testing.
struct TextLineMetrics {
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;  // End byte of visual line content (excluding trailing '\n')
  Points x = 0.0f;
  Points y = 0.0f;
  Points width = 0.0f;
  Points height = 0.0f;
  std::vector<CaretStop> stops;

  bool operator==(const TextLineMetrics&) const = default;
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

// Immutable text payload handed to the platform in MountItem::SetTextLayout / MountSetInputState.
struct PreparedText {
  AttributedText content;
  Points wrap_width = 0.0f;  // 0 means unconstrained / single-line natural width
  Size measured_size;
  std::vector<GlyphRun> runs;
  std::vector<TextSpanRange> span_ranges;
  std::vector<TextLine> lines;
  std::vector<TextCluster> clusters;
  std::vector<TextLineMetrics> line_metrics;
  uint32_t text_byte_len = 0;
  uint32_t line_count = 0;
  bool is_truncated = false;
  bool has_shaped_runs = false;
  bool has_selection_geometry = false;
  bool has_line_metrics = false;

  bool operator==(const PreparedText&) const = default;

  [[nodiscard]] size_t find_line_for_offset(uint32_t byte_offset,
                                            bool upstream_affinity = false) const noexcept {
    if (line_metrics.empty()) return 0;
    size_t match = line_metrics.size() - 1;
    bool found = false;
    for (size_t i = 0; i < line_metrics.size(); ++i) {
      const auto& ln = line_metrics[i];
      if (byte_offset >= ln.start_byte && byte_offset <= ln.end_byte) {
        match = i;
        found = true;
        if (upstream_affinity) return i;
        // If not upstream affinity and the next visual line starts at this exact byte_offset
        // (soft wrap boundary), continue so we land on the start of the next visual line.
        if (i + 1 < line_metrics.size() && line_metrics[i + 1].start_byte == byte_offset) {
          continue;
        }
        return i;
      }
      if (byte_offset < ln.start_byte) {
        return found ? match : (i > 0 ? i - 1 : 0);
      }
    }
    return match;
  }

  [[nodiscard]] Points x_for_offset_on_line(const TextLineMetrics& ln,
                                            uint32_t byte_offset) const noexcept {
    if (ln.stops.empty()) {
      return (byte_offset <= ln.start_byte) ? ln.x : (ln.x + ln.width);
    }
    for (const auto& st : ln.stops) {
      if (st.byte_offset == byte_offset) return st.x;
      if (st.byte_offset > byte_offset) return st.x;
    }
    return ln.stops.back().x;
  }

  [[nodiscard]] uint32_t hit_test_line(const TextLineMetrics& ln, Points x) const noexcept {
    if (ln.stops.empty()) {
      return (x <= ln.x + ln.width * 0.5f) ? ln.start_byte : ln.end_byte;
    }
    if (x <= ln.stops.front().x) return ln.stops.front().byte_offset;
    for (size_t i = 1; i < ln.stops.size(); ++i) {
      Points prev_x = ln.stops[i - 1].x;
      Points cur_x = ln.stops[i].x;
      if (x <= cur_x) {
        Points mid = (prev_x + cur_x) * 0.5f;
        return (x < mid) ? ln.stops[i - 1].byte_offset : ln.stops[i].byte_offset;
      }
    }
    return ln.stops.back().byte_offset;
  }

  [[nodiscard]] Bounds caret_rect(uint32_t byte_offset,
                                  Points fallback_line_height,
                                  bool upstream_affinity = false) const noexcept {
    constexpr Points kCaretWidth = 2.0f;
    if (line_metrics.empty()) {
      Points h = (fallback_line_height > 0.0f) ? fallback_line_height : 20.0f;
      return Bounds{0.0f, 0.0f, kCaretWidth, h};
    }
    size_t idx = find_line_for_offset(byte_offset, upstream_affinity);
    const auto& ln = line_metrics[idx];
    Points x = x_for_offset_on_line(ln, byte_offset);
    Points h = (ln.height > 0.0f) ? ln.height : fallback_line_height;
    return Bounds{x, ln.y, kCaretWidth, h};
  }

  [[nodiscard]] uint32_t move_vertical(uint32_t byte_offset,
                                       int delta_lines,
                                       Points& preferred_x,
                                       bool& upstream_affinity) const noexcept {
    if (line_metrics.empty()) return byte_offset;
    size_t cur_idx = find_line_for_offset(byte_offset, upstream_affinity);
    if (!std::isfinite(preferred_x) || preferred_x < 0.0f) {
      preferred_x = x_for_offset_on_line(line_metrics[cur_idx], byte_offset);
    }
    int target_i = static_cast<int>(cur_idx) + delta_lines;
    if (target_i < 0) {
      upstream_affinity = false;
      return line_metrics.front().start_byte;
    }
    if (target_i >= static_cast<int>(line_metrics.size())) {
      upstream_affinity = false;
      return line_metrics.back().end_byte;
    }
    size_t ti = static_cast<size_t>(target_i);
    const auto& tln = line_metrics[ti];
    uint32_t off = hit_test_line(tln, preferred_x);
    upstream_affinity = (off == tln.end_byte && ti + 1 < line_metrics.size() &&
                         line_metrics[ti + 1].start_byte == off);
    return off;
  }

  [[nodiscard]] uint32_t line_start_offset(uint32_t byte_offset,
                                           bool upstream_affinity = false) const noexcept {
    if (line_metrics.empty()) return 0;
    return line_metrics[find_line_for_offset(byte_offset, upstream_affinity)].start_byte;
  }

  [[nodiscard]] uint32_t line_end_offset(uint32_t byte_offset,
                                         bool upstream_affinity = false,
                                         bool* out_upstream = nullptr) const noexcept {
    if (out_upstream) *out_upstream = false;
    if (line_metrics.empty()) return 0;
    size_t idx = find_line_for_offset(byte_offset, upstream_affinity);
    uint32_t off = line_metrics[idx].end_byte;
    if (out_upstream && idx + 1 < line_metrics.size() &&
        line_metrics[idx + 1].start_byte == off) {
      *out_upstream = true;
    }
    return off;
  }

  // Caret-boundary hit-test: maps local (x, y) to nearest UTF-8 character boundary byte offset.
  // Uses CaretStop line_metrics when has_line_metrics is true (editable <Input>), and shaped
  // TextCluster geometry otherwise (<Text>).
  [[nodiscard]] uint32_t hit_test(Points x, Points y, bool* out_upstream = nullptr) const noexcept;

  // Character-box hit-test: maps local (x, y) to the start byte offset of the character under (x, y).
  [[nodiscard]] uint32_t hit_test_char(Points x, Points y) const noexcept;

  // Expands byte_offset to its enclosing word (or contiguous whitespace/punctuation) UTF-8 range.
  [[nodiscard]] TextRange word_range(uint32_t byte_offset) const noexcept;

  // Expands byte_offset to its enclosing wrapped line UTF-8 byte range.
  [[nodiscard]] TextRange line_range(uint32_t byte_offset) const noexcept;

  // Computes visual selection highlight rectangles (merged per line) for [start_byte, end_byte).
  // Uses CaretStop line_metrics when has_line_metrics is true, and shaped TextClusters otherwise.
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
  // When `include_selection_geometry` is false (the common case for non-selectable <Text>),
  // implementations may skip populating `lines` and `clusters` for maximum throughput.
  [[nodiscard]] virtual std::shared_ptr<const PreparedText> layout(
      const AttributedText& text,
      Points width,
      Points height,
      bool include_selection_geometry = false) {
    (void)include_selection_geometry;
    auto prepared = std::make_shared<PreparedText>();
    prepared->content = text;
    prepared->wrap_width = width;
    prepared->measured_size = Size{width, height};
    return prepared;
  }

  // Produce an immutable PreparedText including per-line caret/hit-test metrics for editable text.
  [[nodiscard]] virtual std::shared_ptr<const PreparedText> layout_with_metrics(
      const AttributedText& text,
      Points width,
      Points height) {
    return layout(text, width, height, true);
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
          run.bg_padding_x = st.bg_padding_x;
          run.bg_radius = st.bg_radius;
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
  [[nodiscard]] std::shared_ptr<const PreparedText> layout(
      const AttributedText& text,
      Points width,
      Points height,
      bool include_selection_geometry = false) override;
  [[nodiscard]] std::shared_ptr<const PreparedText> layout_with_metrics(
      const AttributedText& text,
      Points width,
      Points height) override;
};

}  // namespace cppsh
