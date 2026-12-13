#include "cppsh/core/text.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace cppsh {

namespace {

// Decodes one UTF-8 codepoint starting at `pos`, returning its codepoint and advancing `pos`.
uint32_t decode_utf8_next(std::string_view s, size_t& pos) noexcept {
  if (pos >= s.size()) return 0;
  unsigned char c0 = static_cast<unsigned char>(s[pos]);
  if (c0 < 0x80) {
    ++pos;
    return c0;
  }
  if ((c0 & 0xE0) == 0xC0 && pos + 1 < s.size()) {
    uint32_t cp = (static_cast<uint32_t>(c0 & 0x1F) << 6) |
                  static_cast<uint32_t>(static_cast<unsigned char>(s[pos + 1]) & 0x3F);
    pos += 2;
    return cp;
  }
  if ((c0 & 0xF0) == 0xE0 && pos + 2 < s.size()) {
    uint32_t cp = (static_cast<uint32_t>(c0 & 0x0F) << 12) |
                  (static_cast<uint32_t>(static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 6) |
                  static_cast<uint32_t>(static_cast<unsigned char>(s[pos + 2]) & 0x3F);
    pos += 3;
    return cp;
  }
  if ((c0 & 0xF8) == 0xF0 && pos + 3 < s.size()) {
    uint32_t cp = (static_cast<uint32_t>(c0 & 0x07) << 18) |
                  (static_cast<uint32_t>(static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 12) |
                  (static_cast<uint32_t>(static_cast<unsigned char>(s[pos + 2]) & 0x3F) << 6) |
                  static_cast<uint32_t>(static_cast<unsigned char>(s[pos + 3]) & 0x3F);
    pos += 4;
    return cp;
  }
  ++pos;
  return 0xFFFD;
}

uint32_t clamp_to_utf8_boundary(std::string_view s, uint32_t offset) noexcept {
  uint32_t n = static_cast<uint32_t>(s.size());
  if (offset >= n) return n;
  while (offset > 0 && (static_cast<unsigned char>(s[offset]) & 0xC0) == 0x80) {
    --offset;
  }
  return offset;
}

enum class CharClass : uint8_t {
  Whitespace,
  Word,
  Punctuation,
};

CharClass classify_codepoint(uint32_t cp) noexcept {
  if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\v' || cp == '\f' ||
      cp == 0x00A0 || (cp >= 0x2000 && cp <= 0x200B) || cp == 0x3000) {
    return CharClass::Whitespace;
  }
  if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9') ||
      cp == '_') {
    return CharClass::Word;
  }
  if (cp < 0x80) {
    return CharClass::Punctuation;
  }
  // Common Unicode punctuation blocks
  if ((cp >= 0x2010 && cp <= 0x206F) || (cp >= 0x3001 && cp <= 0x303F) ||
      (cp >= 0xFF01 && cp <= 0xFF0F) || (cp >= 0xFF1A && cp <= 0xFF20) ||
      (cp >= 0xFF3B && cp <= 0xFF40) || (cp >= 0xFF5B && cp <= 0xFF65)) {
    return CharClass::Punctuation;
  }
  return CharClass::Word;
}

// Collects UTF-8 codepoint boundary offsets in [byte_start, byte_end] (including both endpoints).
void collect_cluster_boundaries(const AttributedText& content,
                                uint32_t byte_start,
                                uint32_t byte_end,
                                std::vector<uint32_t>& out) {
  out.clear();
  if (byte_end <= byte_start) return;
  std::string plain = content.plain_text();
  uint32_t len = static_cast<uint32_t>(plain.size());
  uint32_t s = std::min(byte_start, len);
  uint32_t e = std::min(byte_end, len);
  if (e <= s) return;
  size_t pos = s;
  while (pos < e) {
    out.push_back(static_cast<uint32_t>(pos));
    (void)decode_utf8_next(plain, pos);
  }
  out.push_back(e);
}

size_t find_line_index_for_y(const std::vector<TextLine>& lines, Points y) noexcept {
  if (lines.empty()) return 0;
  if (y < lines.front().y) return 0;
  if (y >= lines.back().y + lines.back().height) return lines.size() - 1;

  size_t best = 0;
  float best_dist = std::numeric_limits<float>::infinity();
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto& l = lines[i];
    if (y >= l.y && y < l.y + l.height) {
      return i;
    }
    float mid = l.y + l.height * 0.5f;
    float d = std::fabs(y - mid);
    if (d < best_dist) {
      best_dist = d;
      best = i;
    }
  }
  return best;
}

}  // namespace

uint32_t PreparedText::hit_test(Points x, Points y, bool* out_upstream) const noexcept {
  if (out_upstream) *out_upstream = false;
  if (has_line_metrics && !line_metrics.empty()) {
    size_t chosen = line_metrics.size() - 1;
    if (y <= line_metrics.front().y) {
      chosen = 0;
    } else {
      for (size_t i = 0; i < line_metrics.size(); ++i) {
        const auto& ln = line_metrics[i];
        if (y < ln.y + ln.height) {
          chosen = i;
          break;
        }
      }
    }
    const auto& ln = line_metrics[chosen];
    uint32_t off = hit_test_line(ln, x);
    if (out_upstream && off == ln.end_byte && chosen + 1 < line_metrics.size() &&
        line_metrics[chosen + 1].start_byte == off) {
      *out_upstream = true;
    }
    return off;
  }

  if (lines.empty()) return 0;
  size_t line_idx = find_line_index_for_y(lines, y);
  const TextLine& line = lines[line_idx];
  if (line.cluster_count == 0 || line.cluster_start >= clusters.size()) {
    return line.byte_start;
  }

  uint32_t end_idx =
      std::min<uint32_t>(line.cluster_start + line.cluster_count, static_cast<uint32_t>(clusters.size()));
  if (end_idx <= line.cluster_start) return line.byte_start;

  const TextCluster& first = clusters[line.cluster_start];
  const TextCluster& last = clusters[end_idx - 1];

  if (x <= first.x) {
    return first.is_rtl ? first.byte_end : first.byte_start;
  }
  if (x >= last.x + last.width) {
    return last.is_rtl ? last.byte_start : last.byte_end;
  }

  for (uint32_t i = line.cluster_start; i < end_idx; ++i) {
    const TextCluster& c = clusters[i];
    bool is_last = (i + 1 == end_idx);
    if (x < c.x + c.width || is_last) {
      // Fast path for single-byte ASCII or single-codepoint clusters (no allocations).
      // Only subdivide when a single shaped cluster covers multiple codepoints (e.g., ligatures).
      if (c.byte_end > c.byte_start + 1 && c.width > 0.0f) {
        std::vector<uint32_t> bounds;
        collect_cluster_boundaries(content, c.byte_start, c.byte_end, bounds);
        if (bounds.size() > 2) {
          size_t n_cp = bounds.size() - 1;
          float frac = std::clamp((x - c.x) / c.width, 0.0f, 1.0f);
          if (c.is_rtl) frac = 1.0f - frac;
          size_t idx = static_cast<size_t>(std::lround(frac * static_cast<float>(n_cp)));
          idx = std::min(idx, n_cp);
          return bounds[idx];
        }
      }
      float mid = c.x + c.width * 0.5f;
      if (!c.is_rtl) {
        return (x < mid) ? c.byte_start : c.byte_end;
      }
      return (x < mid) ? c.byte_end : c.byte_start;
    }
  }

  return last.is_rtl ? last.byte_start : last.byte_end;
}

uint32_t PreparedText::hit_test_char(Points x, Points y) const noexcept {
  if (lines.empty()) return 0;
  size_t line_idx = find_line_index_for_y(lines, y);
  const TextLine& line = lines[line_idx];
  if (line.cluster_count == 0 || line.cluster_start >= clusters.size()) {
    return line.byte_start;
  }

  uint32_t end_idx =
      std::min<uint32_t>(line.cluster_start + line.cluster_count, static_cast<uint32_t>(clusters.size()));
  if (end_idx <= line.cluster_start) return line.byte_start;

  const TextCluster& first = clusters[line.cluster_start];
  const TextCluster& last = clusters[end_idx - 1];

  auto pick_cp_start = [&](const TextCluster& c, Points px) -> uint32_t {
    if (c.byte_end > c.byte_start + 1 && c.width > 0.0f) {
      std::vector<uint32_t> bounds;
      collect_cluster_boundaries(content, c.byte_start, c.byte_end, bounds);
      if (bounds.size() > 2) {
        size_t n_cp = bounds.size() - 1;
        float frac = std::clamp((px - c.x) / c.width, 0.0f, 0.9999f);
        if (c.is_rtl) frac = std::clamp(1.0f - frac, 0.0f, 0.9999f);
        size_t idx = std::min(static_cast<size_t>(frac * static_cast<float>(n_cp)), n_cp - 1);
        return bounds[idx];
      }
    }
    return c.byte_start;
  };

  if (x <= first.x) return pick_cp_start(first, first.x);
  if (x >= last.x + last.width) return pick_cp_start(last, last.x + last.width);

  for (uint32_t i = line.cluster_start; i < end_idx; ++i) {
    const TextCluster& c = clusters[i];
    bool is_last = (i + 1 == end_idx);
    if (x < c.x + c.width || is_last) {
      return pick_cp_start(c, x);
    }
  }
  return last.byte_start;
}

TextRange PreparedText::word_range(uint32_t byte_offset) const noexcept {
  std::string plain = content.plain_text();
  if (plain.empty()) return TextRange{0, 0};

  struct CpSpan {
    uint32_t start;
    uint32_t end;
    CharClass cls;
  };
  std::vector<CpSpan> cps;
  cps.reserve(plain.size());
  size_t pos = 0;
  while (pos < plain.size()) {
    uint32_t s = static_cast<uint32_t>(pos);
    uint32_t cp = decode_utf8_next(plain, pos);
    uint32_t e = static_cast<uint32_t>(pos);
    cps.push_back(CpSpan{s, e, classify_codepoint(cp)});
  }
  if (cps.empty()) return TextRange{0, 0};

  size_t target = cps.size() - 1;
  if (byte_offset < plain.size()) {
    for (size_t i = 0; i < cps.size(); ++i) {
      if (byte_offset < cps[i].end) {
        target = i;
        break;
      }
    }
  }

  CharClass cls = cps[target].cls;
  size_t lo = target;
  while (lo > 0 && cps[lo - 1].cls == cls) {
    --lo;
  }
  size_t hi = target;
  while (hi + 1 < cps.size() && cps[hi + 1].cls == cls) {
    ++hi;
  }
  return TextRange{cps[lo].start, cps[hi].end};
}

TextRange PreparedText::line_range(uint32_t byte_offset) const noexcept {
  if (lines.empty()) {
    return TextRange{0, text_byte_len};
  }
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto& l = lines[i];
    bool is_last = (i + 1 == lines.size());
    uint32_t next_start = is_last ? text_byte_len : lines[i + 1].byte_start;
    if (byte_offset <= l.byte_end || byte_offset < next_start || is_last) {
      return TextRange{l.byte_start, l.byte_end};
    }
  }
  return TextRange{lines.back().byte_start, lines.back().byte_end};
}

std::vector<Bounds> PreparedText::selection_rects(uint32_t start_byte, uint32_t end_byte) const {
  std::vector<Bounds> out;
  if (has_line_metrics && !line_metrics.empty()) {
    uint32_t sel_start = start_byte;
    uint32_t sel_end = end_byte;
    if (sel_start == sel_end) return out;
    if (sel_start > sel_end) std::swap(sel_start, sel_end);

    for (size_t i = 0; i < line_metrics.size(); ++i) {
      const auto& ln = line_metrics[i];
      // A line overlaps [sel_start, sel_end) if sel_end > ln.start_byte && sel_start <= ln.end_byte
      // (and if sel_start == ln.end_byte, only highlight newline width when selection spans past this line).
      bool spans_past_newline = (i + 1 < line_metrics.size() &&
                                 line_metrics[i + 1].start_byte > ln.end_byte &&
                                 sel_end >= line_metrics[i + 1].start_byte);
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

  if (start_byte > end_byte) std::swap(start_byte, end_byte);
  uint32_t limit = text_byte_len;
  if (limit == 0 && !content.empty()) {
    for (const auto& s : content.spans) limit += static_cast<uint32_t>(s.text.size());
  }
  start_byte = std::min(start_byte, limit);
  end_byte = std::min(end_byte, limit);
  if (start_byte >= end_byte || lines.empty()) return out;

  std::vector<std::pair<Points, Points>> intervals;
  std::vector<uint32_t> cp_bounds;

  for (const TextLine& line : lines) {
    if (line.cluster_count == 0) {
      if (start_byte <= line.byte_start && line.byte_end < end_byte) {
        out.push_back(Bounds{line.x, line.y, std::max(4.0f, line.height * 0.3f), line.height});
      }
      continue;
    }

    uint32_t end_idx = std::min<uint32_t>(line.cluster_start + line.cluster_count,
                                          static_cast<uint32_t>(clusters.size()));
    intervals.clear();
    for (uint32_t i = line.cluster_start; i < end_idx; ++i) {
      const TextCluster& c = clusters[i];
      if (c.byte_end <= start_byte || c.byte_start >= end_byte) continue;

      uint32_t ov_s = std::max(c.byte_start, start_byte);
      uint32_t ov_e = std::min(c.byte_end, end_byte);
      if (ov_s == c.byte_start && ov_e == c.byte_end) {
        if (c.width > 0.0f) {
          intervals.emplace_back(c.x, c.x + c.width);
        }
      } else if (c.width > 0.0f) {
        // Sub-cluster (ligature) proportional slice by codepoint count
        collect_cluster_boundaries(content, c.byte_start, c.byte_end, cp_bounds);
        if (cp_bounds.size() > 2) {
          size_t n_cp = cp_bounds.size() - 1;
          size_t idx0 = 0;
          size_t idx1 = n_cp;
          for (size_t k = 0; k < n_cp; ++k) {
            if (cp_bounds[k] <= ov_s) idx0 = k;
            if (cp_bounds[k + 1] <= ov_e) idx1 = k + 1;
          }
          float f0 = static_cast<float>(idx0) / static_cast<float>(n_cp);
          float f1 = static_cast<float>(idx1) / static_cast<float>(n_cp);
          if (c.is_rtl) {
            float r0 = 1.0f - f1;
            float r1 = 1.0f - f0;
            f0 = r0;
            f1 = r1;
          }
          if (f1 > f0) {
            intervals.emplace_back(c.x + c.width * f0, c.x + c.width * f1);
          }
        } else {
          intervals.emplace_back(c.x, c.x + c.width);
        }
      }
    }

    if (intervals.empty()) continue;
    std::sort(intervals.begin(), intervals.end());

    Points cur_x0 = intervals[0].first;
    Points cur_x1 = intervals[0].second;
    for (size_t k = 1; k < intervals.size(); ++k) {
      if (intervals[k].first <= cur_x1 + 0.5f) {
        cur_x1 = std::max(cur_x1, intervals[k].second);
      } else {
        if (cur_x1 > cur_x0) {
          out.push_back(Bounds{cur_x0, line.y, cur_x1 - cur_x0, line.height});
        }
        cur_x0 = intervals[k].first;
        cur_x1 = intervals[k].second;
      }
    }
    if (cur_x1 > cur_x0) {
      out.push_back(Bounds{cur_x0, line.y, cur_x1 - cur_x0, line.height});
    }
  }

  return out;
}

std::string PreparedText::slice_text(uint32_t start_byte, uint32_t end_byte) const {
  if (start_byte > end_byte) std::swap(start_byte, end_byte);
  std::string plain = content.plain_text();
  uint32_t s = clamp_to_utf8_boundary(plain, start_byte);
  uint32_t e = clamp_to_utf8_boundary(plain, end_byte);
  if (s >= e) return {};
  return plain.substr(s, e - s);
}

namespace {

void populate_fallback_prepared(PreparedText& prepared,
                                const AttributedText& text,
                                Points width,
                                bool include_metrics,
                                bool respect_number_of_lines) {
  Points max_font = 16.0f;
  std::optional<Points> explicit_lh;
  uint32_t total_bytes = 0;
  for (const auto& span : text.spans) {
    max_font = std::max(max_font, span.style.font_size);
    total_bytes += static_cast<uint32_t>(span.text.size());
    if (span.style.line_height.has_value()) {
      explicit_lh = explicit_lh.has_value() ? std::max(*explicit_lh, *span.style.line_height)
                                            : *span.style.line_height;
    }
  }
  prepared.text_byte_len = total_bytes;
  Points line_h = explicit_lh.value_or(std::ceil(max_font * 1.25f));
  bool wrap = (width > 0.0f && std::isfinite(width));
  int32_t max_lines =
      (respect_number_of_lines && text.number_of_lines > 0) ? text.number_of_lines : INT32_MAX;

  if (text.empty()) {
    if (include_metrics) {
      TextLine empty_tl;
      empty_tl.height = line_h;
      prepared.lines.push_back(empty_tl);

      TextLineMetrics empty_lm;
      empty_lm.height = line_h;
      empty_lm.stops.push_back(CaretStop{0, 0.0f});
      prepared.line_metrics.push_back(std::move(empty_lm));
      prepared.line_count = 1;
      prepared.has_line_metrics = true;
    }
    return;
  }

  TextLine cur_line;
  cur_line.x = 0.0f;
  cur_line.y = 0.0f;
  cur_line.height = line_h;
  cur_line.cluster_start = 0;

  TextLineMetrics cur_metrics;
  cur_metrics.x = 0.0f;
  cur_metrics.y = 0.0f;
  cur_metrics.height = line_h;
  if (include_metrics) {
    cur_metrics.stops.push_back(CaretStop{0, 0.0f});
  }

  Points pen_x = 0.0f;
  uint32_t byte_acc = 0;

  auto flush_line = [&](uint32_t next_byte_start) {
    cur_line.width = pen_x;
    cur_line.cluster_count =
        static_cast<uint32_t>(prepared.clusters.size()) - cur_line.cluster_start;
    prepared.lines.push_back(cur_line);

    if (include_metrics) {
      cur_metrics.width = pen_x;
      prepared.line_metrics.push_back(std::move(cur_metrics));
    }

    Points next_y = static_cast<Points>(prepared.lines.size()) * line_h;
    cur_line = TextLine{};
    cur_line.byte_start = next_byte_start;
    cur_line.byte_end = next_byte_start;
    cur_line.x = 0.0f;
    cur_line.y = next_y;
    cur_line.height = line_h;
    cur_line.cluster_start = static_cast<uint32_t>(prepared.clusters.size());

    if (include_metrics) {
      cur_metrics = TextLineMetrics{};
      cur_metrics.start_byte = next_byte_start;
      cur_metrics.end_byte = next_byte_start;
      cur_metrics.x = 0.0f;
      cur_metrics.y = next_y;
      cur_metrics.height = line_h;
      cur_metrics.stops.push_back(CaretStop{next_byte_start, 0.0f});
    }
    pen_x = 0.0f;
  };

  for (const auto& span : text.spans) {
    Points cw = span.style.font_size * 0.6f + span.style.letter_spacing;
    if (cw <= 0.0f) cw = 9.6f;
    size_t pos = 0;
    while (pos < span.text.size()) {
      if (static_cast<int32_t>(prepared.lines.size()) >= max_lines) break;
      uint32_t cp_start = byte_acc + static_cast<uint32_t>(pos);
      uint32_t cp = decode_utf8_next(span.text, pos);
      uint32_t cp_end = byte_acc + static_cast<uint32_t>(pos);
      if (cp == '\n') {
        flush_line(cp_end);
        continue;
      }
      if (wrap && pen_x > 0.0f && pen_x + cw > width &&
          static_cast<int32_t>(prepared.lines.size()) + 1 < max_lines) {
        flush_line(cp_start);
      }
      prepared.clusters.push_back(TextCluster{cp_start, cp_end, pen_x, cw, false});
      pen_x += cw;
      cur_line.byte_end = cp_end;
      if (include_metrics) {
        cur_metrics.end_byte = cp_end;
        cur_metrics.stops.push_back(CaretStop{cp_end, pen_x});
      }
    }
    byte_acc += static_cast<uint32_t>(span.text.size());
  }

  if (static_cast<int32_t>(prepared.lines.size()) < max_lines) {
    cur_line.width = pen_x;
    cur_line.cluster_count =
        static_cast<uint32_t>(prepared.clusters.size()) - cur_line.cluster_start;
    prepared.lines.push_back(cur_line);
    if (include_metrics) {
      cur_metrics.width = pen_x;
      prepared.line_metrics.push_back(std::move(cur_metrics));
    }
  }
  prepared.line_count = static_cast<uint32_t>(prepared.lines.size());
  prepared.has_line_metrics = include_metrics;
}

}  // namespace

Size FallbackTextEngine::measure(const AttributedText& text, Points max_width) {
  if (text.empty()) {
    return Size{0.0f, 0.0f};
  }

  Points max_font = 16.0f;
  std::optional<Points> explicit_lh;
  for (const auto& span : text.spans) {
    max_font = std::max(max_font, span.style.font_size);
    if (span.style.line_height.has_value() && *span.style.line_height > 0.0f) {
      explicit_lh = explicit_lh.has_value() ? std::max(*explicit_lh, *span.style.line_height)
                                            : *span.style.line_height;
    }
  }
  const Points line_h = explicit_lh.value_or(std::ceil(max_font * 1.25f));
  const bool wrap = (max_width > 0.0f && std::isfinite(max_width));
  const int32_t max_lines = (text.number_of_lines > 0) ? text.number_of_lines : INT32_MAX;

  Points pen_x = 0.0f;
  Points max_line_w = 0.0f;
  int32_t finished_lines = 0;

  for (const auto& span : text.spans) {
    Points cw = span.style.font_size * 0.6f + span.style.letter_spacing;
    if (cw <= 0.0f) cw = 9.6f;
    size_t pos = 0;
    while (pos < span.text.size()) {
      if (finished_lines >= max_lines) break;
      uint32_t cp = decode_utf8_next(span.text, pos);
      if (cp == '\n') {
        max_line_w = std::max(max_line_w, std::ceil(pen_x));
        ++finished_lines;
        pen_x = 0.0f;
        continue;
      }
      if (wrap && pen_x > 0.0f && pen_x + cw > max_width && finished_lines + 1 < max_lines) {
        max_line_w = std::max(max_line_w, std::ceil(pen_x));
        ++finished_lines;
        pen_x = 0.0f;
      }
      pen_x += cw;
    }
  }

  int32_t total_lines = finished_lines;
  if (finished_lines < max_lines) {
    max_line_w = std::max(max_line_w, std::ceil(pen_x));
    ++total_lines;
  }
  Points out_w = max_line_w;
  if (wrap && total_lines > 1) {
    out_w = std::min(out_w, max_width);
  }
  return Size{out_w, static_cast<Points>(total_lines) * line_h};
}

std::shared_ptr<const PreparedText> FallbackTextEngine::layout(const AttributedText& text,
                                                               Points width,
                                                               Points height,
                                                               bool include_selection_geometry) {
  auto prepared = std::make_shared<PreparedText>();
  prepared->content = text;
  prepared->wrap_width = width;
  prepared->measured_size = Size{width, height};
  uint32_t span_acc = 0;
  for (const auto& sp : text.spans) {
    uint32_t next = span_acc + static_cast<uint32_t>(sp.text.size());
    if (sp.owner_element != kInvalidNodeId) {
      prepared->span_ranges.push_back(TextSpanRange{span_acc, next, sp.owner_element});
    }
    span_acc = next;
  }
  if (include_selection_geometry) {
    populate_fallback_prepared(*prepared, text, width, /*include_metrics=*/false,
                               /*respect_number_of_lines=*/true);
    prepared->has_selection_geometry = true;
  } else {
    uint32_t total_bytes = 0;
    for (const auto& span : text.spans) {
      total_bytes += static_cast<uint32_t>(span.text.size());
    }
    prepared->text_byte_len = total_bytes;
    prepared->has_selection_geometry = false;
  }
  return prepared;
}

std::shared_ptr<const PreparedText> FallbackTextEngine::layout_with_metrics(
    const AttributedText& text,
    Points width,
    Points height) {
  auto prepared = std::make_shared<PreparedText>();
  prepared->content = text;
  prepared->wrap_width = width;
  prepared->measured_size = Size{width, height};
  populate_fallback_prepared(*prepared, text, width, /*include_metrics=*/true,
                             /*respect_number_of_lines=*/false);
  prepared->has_selection_geometry = true;
  return prepared;
}

}  // namespace cppsh
