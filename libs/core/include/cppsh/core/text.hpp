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

// Immutable text payload handed to the platform in MountItem::SetTextLayout / MountSetInputState.
struct PreparedText {
  AttributedText content;
  Points wrap_width = 0.0f;  // 0 means unconstrained / single-line natural width
  Size measured_size;
  std::vector<GlyphRun> runs;
  std::vector<TextLineMetrics> lines;
  uint32_t line_count = 0;
  bool is_truncated = false;
  bool has_shaped_runs = false;
  bool has_line_metrics = false;

  bool operator==(const PreparedText&) const = default;

  [[nodiscard]] size_t find_line_for_offset(uint32_t byte_offset,
                                            bool upstream_affinity = false) const noexcept {
    if (lines.empty()) return 0;
    size_t match = lines.size() - 1;
    bool found = false;
    for (size_t i = 0; i < lines.size(); ++i) {
      const auto& ln = lines[i];
      if (byte_offset >= ln.start_byte && byte_offset <= ln.end_byte) {
        match = i;
        found = true;
        if (upstream_affinity) return i;
        // If not upstream affinity and the next visual line starts at this exact byte_offset
        // (soft wrap boundary), continue so we land on the start of the next visual line.
        if (i + 1 < lines.size() && lines[i + 1].start_byte == byte_offset) {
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
    if (lines.empty()) {
      Points h = (fallback_line_height > 0.0f) ? fallback_line_height : 20.0f;
      return Bounds{0.0f, 0.0f, kCaretWidth, h};
    }
    size_t idx = find_line_for_offset(byte_offset, upstream_affinity);
    const auto& ln = lines[idx];
    Points x = x_for_offset_on_line(ln, byte_offset);
    Points h = (ln.height > 0.0f) ? ln.height : fallback_line_height;
    return Bounds{x, ln.y, kCaretWidth, h};
  }

  [[nodiscard]] uint32_t hit_test(Points x, Points y, bool* out_upstream = nullptr) const noexcept {
    if (out_upstream) *out_upstream = false;
    if (lines.empty()) return 0;
    size_t chosen = lines.size() - 1;
    if (y <= lines.front().y) {
      chosen = 0;
    } else {
      for (size_t i = 0; i < lines.size(); ++i) {
        const auto& ln = lines[i];
        if (y < ln.y + ln.height) {
          chosen = i;
          break;
        }
      }
    }
    const auto& ln = lines[chosen];
    uint32_t off = hit_test_line(ln, x);
    if (out_upstream && off == ln.end_byte && chosen + 1 < lines.size() &&
        lines[chosen + 1].start_byte == off) {
      *out_upstream = true;
    }
    return off;
  }

  [[nodiscard]] uint32_t move_vertical(uint32_t byte_offset,
                                       int delta_lines,
                                       Points& preferred_x,
                                       bool& upstream_affinity) const noexcept {
    if (lines.empty()) return byte_offset;
    size_t cur_idx = find_line_for_offset(byte_offset, upstream_affinity);
    if (!std::isfinite(preferred_x) || preferred_x < 0.0f) {
      preferred_x = x_for_offset_on_line(lines[cur_idx], byte_offset);
    }
    int target_i = static_cast<int>(cur_idx) + delta_lines;
    if (target_i < 0) {
      upstream_affinity = false;
      return lines.front().start_byte;
    }
    if (target_i >= static_cast<int>(lines.size())) {
      upstream_affinity = false;
      return lines.back().end_byte;
    }
    size_t ti = static_cast<size_t>(target_i);
    const auto& tln = lines[ti];
    uint32_t off = hit_test_line(tln, preferred_x);
    upstream_affinity =
        (off == tln.end_byte && ti + 1 < lines.size() && lines[ti + 1].start_byte == off);
    return off;
  }

  [[nodiscard]] uint32_t line_start_offset(uint32_t byte_offset,
                                           bool upstream_affinity = false) const noexcept {
    if (lines.empty()) return 0;
    return lines[find_line_for_offset(byte_offset, upstream_affinity)].start_byte;
  }

  [[nodiscard]] uint32_t line_end_offset(uint32_t byte_offset,
                                         bool upstream_affinity = false,
                                         bool* out_upstream = nullptr) const noexcept {
    if (out_upstream) *out_upstream = false;
    if (lines.empty()) return 0;
    size_t idx = find_line_for_offset(byte_offset, upstream_affinity);
    uint32_t off = lines[idx].end_byte;
    if (out_upstream && idx + 1 < lines.size() && lines[idx + 1].start_byte == off) {
      *out_upstream = true;
    }
    return off;
  }

  [[nodiscard]] std::vector<Bounds> selection_rects(uint32_t sel_start, uint32_t sel_end) const {
    std::vector<Bounds> out;
    if (sel_start == sel_end || lines.empty()) return out;
    if (sel_start > sel_end) std::swap(sel_start, sel_end);

    for (size_t i = 0; i < lines.size(); ++i) {
      const auto& ln = lines[i];
      // A line overlaps [sel_start, sel_end) if sel_end > ln.start_byte && sel_start <= ln.end_byte
      // (and if sel_start == ln.end_byte, only highlight newline width when selection spans past this line).
      bool spans_past_newline =
          (i + 1 < lines.size() && lines[i + 1].start_byte > ln.end_byte && sel_end >= lines[i + 1].start_byte);
      if (sel_end <= ln.start_byte) break;
      if (sel_start > ln.end_byte) continue;
      if (sel_start == ln.end_byte && !spans_past_newline) continue;

      uint32_t a = std::max(sel_start, ln.start_byte);
      uint32_t b = std::min(sel_end, ln.end_byte);
      Points x0 = x_for_offset_on_line(ln, a);
      Points x1 = x_for_offset_on_line(ln, b);
      if (spans_past_newline) {
        x1 = std::max(x1, ln.x + ln.width + 6.0f);
      }
      if (x1 > x0) {
        out.push_back(Bounds{x0, ln.y, x1 - x0, ln.height});
      }
    }
    return out;
  }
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

  // Produce an immutable PreparedText including per-line caret/hit-test metrics for editable text.
  [[nodiscard]] virtual std::shared_ptr<const PreparedText> layout_with_metrics(
      const AttributedText& text,
      Points width,
      Points height) {
    return layout(text, width, height);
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
  [[nodiscard]] Size measure(const AttributedText& text, Points max_width) override {
    if (text.empty()) {
      return Size{0.0f, 0.0f};
    }

    auto lines = build_fallback_lines(text, max_width);
    if (text.number_of_lines > 0 &&
        lines.size() > static_cast<size_t>(text.number_of_lines)) {
      lines.resize(static_cast<size_t>(text.number_of_lines));
    }
    Points out_w = 0.0f;
    Points out_h = 0.0f;
    for (const auto& ln : lines) {
      out_w = std::max(out_w, std::ceil(ln.width));
      out_h = std::max(out_h, ln.y + ln.height);
    }
    if (max_width > 0.0f && std::isfinite(max_width) && lines.size() > 1) {
      out_w = std::min(out_w, max_width);
    }
    return Size{out_w, out_h};
  }

  [[nodiscard]] std::shared_ptr<const PreparedText> layout_with_metrics(
      const AttributedText& text,
      Points width,
      Points height) override {
    auto prepared = std::make_shared<PreparedText>();
    prepared->content = text;
    prepared->wrap_width = width;
    prepared->measured_size = Size{width, height};
    prepared->lines = build_fallback_lines(text, width);
    prepared->line_count = static_cast<uint32_t>(prepared->lines.size());
    prepared->has_line_metrics = true;
    return prepared;
  }

 private:
  static std::vector<TextLineMetrics> build_fallback_lines(const AttributedText& text,
                                                           Points max_width) {
    Points max_font = 16.0f;
    std::optional<Points> explicit_lh;
    Points char_advance = 16.0f * 0.6f;
    for (const auto& span : text.spans) {
      max_font = std::max(max_font, span.style.font_size);
      char_advance = std::max(char_advance, span.style.font_size * 0.6f + span.style.letter_spacing);
      if (span.style.line_height.has_value()) {
        explicit_lh = explicit_lh.has_value()
                          ? std::max(*explicit_lh, *span.style.line_height)
                          : *span.style.line_height;
      }
    }
    if (char_advance <= 0.0f) char_advance = 9.6f;
    Points line_h = explicit_lh.value_or(std::ceil(max_font * 1.25f));
    std::string full = text.plain_text();
    const bool wrap = (max_width > 0.0f && std::isfinite(max_width));

    std::vector<TextLineMetrics> out;
    Points cur_y = 0.0f;
    uint32_t i = 0;
    const uint32_t n = static_cast<uint32_t>(full.size());

    auto start_line = [&](uint32_t start_b) {
      TextLineMetrics ln;
      ln.start_byte = start_b;
      ln.end_byte = start_b;
      ln.x = 0.0f;
      ln.y = cur_y;
      ln.width = 0.0f;
      ln.height = line_h;
      ln.stops.push_back(CaretStop{start_b, 0.0f});
      out.push_back(std::move(ln));
      cur_y += line_h;
    };

    start_line(0);
    while (i < n) {
      if (full[i] == '\n') {
        ++i;
        start_line(i);
        continue;
      }
      uint32_t next_i = i + 1;
      while (next_i < n && (static_cast<unsigned char>(full[next_i]) & 0xC0) == 0x80) {
        ++next_i;
      }
      if (wrap && out.back().width > 0.0f && out.back().width + char_advance > max_width) {
        start_line(i);
      }
      auto& ln = out.back();
      ln.width += char_advance;
      ln.end_byte = next_i;
      ln.stops.push_back(CaretStop{next_i, ln.width});
      i = next_i;
    }
    return out;
  }
};

}  // namespace cppsh
