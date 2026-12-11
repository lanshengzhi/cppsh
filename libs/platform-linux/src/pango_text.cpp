#include "cppsh/platform/linux/pango_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace cppsh::linux_platform {

namespace {

constexpr size_t kMaxMeasureCacheEntries = 4096;
constexpr size_t kMaxShapedCacheEntries = 1024;
constexpr uint32_t kGlyphEmpty = 0x0FFFFFFFu;

PangoWeight to_pango_weight(FontWeight w) noexcept {
  switch (w) {
    case FontWeight::Normal:
      return PANGO_WEIGHT_NORMAL;
    case FontWeight::Medium:
      return PANGO_WEIGHT_MEDIUM;
    case FontWeight::SemiBold:
      return PANGO_WEIGHT_SEMIBOLD;
    case FontWeight::Bold:
      return PANGO_WEIGHT_BOLD;
  }
  return PANGO_WEIGHT_NORMAL;
}

PangoAlignment to_pango_align(TextAlign a) noexcept {
  switch (a) {
    case TextAlign::Left:
      return PANGO_ALIGN_LEFT;
    case TextAlign::Center:
      return PANGO_ALIGN_CENTER;
    case TextAlign::Right:
      return PANGO_ALIGN_RIGHT;
  }
  return PANGO_ALIGN_LEFT;
}

guint16 to_u16_color(float c) noexcept {
  float clamped = std::clamp(c, 0.0f, 1.0f);
  return static_cast<guint16>(std::lround(clamped * 65535.0f));
}

inline void hash_combine(uint64_t& h, uint64_t v) noexcept {
  h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
}

inline uint64_t hash_bytes(std::string_view s) noexcept {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  return h;
}

inline uint32_t float_bits(float f) noexcept {
  uint32_t u = 0;
  std::memcpy(&u, &f, sizeof(u));
  return u;
}

inline int32_t quantize_width(Points w) noexcept {
  if (w <= 0.0f || !std::isfinite(w)) return 0;
  return static_cast<int32_t>(std::lround(w * 100.0f));
}

}  // namespace

void configure_pango_layout(PangoLayout* layout,
                            const AttributedText& text,
                            Points max_width,
                            bool include_colors) {
  std::string full_text;
  size_t approx = 0;
  for (const auto& span : text.spans) approx += span.text.size();
  full_text.reserve(approx);

  PangoAttrList* attrs = pango_attr_list_new();

  for (const auto& span : text.spans) {
    guint start = static_cast<guint>(full_text.size());
    full_text += span.text;
    guint end = static_cast<guint>(full_text.size());
    if (start == end) continue;

    auto insert_attr = [&](PangoAttribute* attr) {
      attr->start_index = start;
      attr->end_index = end;
      pango_attr_list_insert(attrs, attr);
    };

    insert_attr(pango_attr_size_new_absolute(
        static_cast<int>(std::lround(span.style.font_size * static_cast<float>(PANGO_SCALE)))));
    insert_attr(pango_attr_weight_new(to_pango_weight(span.style.font_weight)));

    if (!span.style.font_family.empty()) {
      insert_attr(pango_attr_family_new(span.style.font_family.c_str()));
    } else {
      insert_attr(pango_attr_family_new("Sans"));
    }

    if (span.style.line_height.has_value() && *span.style.line_height > 0.0f) {
      insert_attr(pango_attr_line_height_new_absolute(static_cast<int>(
          std::lround(*span.style.line_height * static_cast<float>(PANGO_SCALE)))));
    }

    if (include_colors) {
      insert_attr(pango_attr_foreground_new(to_u16_color(span.style.color.r),
                                            to_u16_color(span.style.color.g),
                                            to_u16_color(span.style.color.b)));
      if (span.style.color.a < 1.0f) {
        insert_attr(pango_attr_foreground_alpha_new(to_u16_color(span.style.color.a)));
      }
    }
  }

  pango_layout_set_font_description(layout, nullptr);
  pango_layout_set_text(layout, full_text.c_str(), static_cast<int>(full_text.size()));
  pango_layout_set_attributes(layout, attrs);
  pango_attr_list_unref(attrs);

  pango_layout_set_alignment(layout, to_pango_align(text.align));
  pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);

  if (max_width > 0.0f && std::isfinite(max_width)) {
    pango_layout_set_width(
        layout, static_cast<int>(std::ceil(max_width * static_cast<float>(PANGO_SCALE))));
  } else {
    pango_layout_set_width(layout, -1);
  }
}

PangoTextEngine::PangoTextEngine() {
  font_map_ = pango_cairo_font_map_new();
  context_ = pango_font_map_create_context(font_map_);

  cairo_font_options_t* fopts = cairo_font_options_create();
  cairo_font_options_set_hint_metrics(fopts, CAIRO_HINT_METRICS_OFF);
  pango_cairo_context_set_font_options(context_, fopts);
  cairo_font_options_destroy(fopts);
  pango_context_set_round_glyph_positions(context_, FALSE);
}

PangoTextEngine::~PangoTextEngine() {
  font_desc_cache_.clear();
  for (auto& [_, desc] : font_desc_objs_) {
    if (desc) pango_font_description_free(desc);
  }
  font_desc_objs_.clear();
  for (auto& slot : layout_ring_) {
    if (slot.layout) {
      g_object_unref(slot.layout);
      slot.layout = nullptr;
    }
  }
  if (context_) {
    g_object_unref(context_);
    context_ = nullptr;
  }
  if (font_map_) {
    g_object_unref(font_map_);
    font_map_ = nullptr;
  }
}

void PangoTextEngine::set_scale_factor(float /*scale*/) {}

PangoFontDescription* PangoTextEngine::get_font_desc(const TextStyle& style) {
  FontDescKey k{
      style.font_family.empty() ? std::string("Sans") : style.font_family,
      static_cast<int32_t>(std::lround(style.font_size * static_cast<float>(PANGO_SCALE))),
      style.font_weight,
  };
  if (auto it = font_desc_objs_.find(k); it != font_desc_objs_.end()) {
    return it->second;
  }
  PangoFontDescription* desc = pango_font_description_new();
  pango_font_description_set_family(desc, k.family.c_str());
  pango_font_description_set_weight(desc, to_pango_weight(k.weight));
  pango_font_description_set_absolute_size(desc, static_cast<double>(k.size_pu));
  font_desc_objs_.emplace(std::move(k), desc);
  return desc;
}

void PangoTextEngine::configure_fast(PangoLayout* layout,
                                     const AttributedText& text,
                                     Points max_width) {
  // Fast path: 99% of texts have 1 span and no explicit line_height -> ZERO PangoAttrList allocs!
  if (text.spans.size() == 1 && !text.spans[0].style.line_height.has_value()) {
    const auto& span = text.spans[0];
    pango_layout_set_attributes(layout, nullptr);
    pango_layout_set_font_description(layout, get_font_desc(span.style));
    pango_layout_set_text(layout, span.text.data(), static_cast<int>(span.text.size()));
    pango_layout_set_alignment(layout, to_pango_align(text.align));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    if (max_width > 0.0f && std::isfinite(max_width)) {
      pango_layout_set_width(
          layout, static_cast<int>(std::ceil(max_width * static_cast<float>(PANGO_SCALE))));
    } else {
      pango_layout_set_width(layout, -1);
    }
    return;
  }
  configure_pango_layout(layout, text, max_width, /*include_colors=*/false);
}

uint64_t PangoTextEngine::hash_text_metrics(const AttributedText& text) noexcept {
  uint64_t h = static_cast<uint64_t>(text.align) + 1;
  hash_combine(h, text.spans.size());
  for (const auto& s : text.spans) {
    hash_combine(h, hash_bytes(s.text));
    hash_combine(h, float_bits(s.style.font_size));
    hash_combine(h, static_cast<uint64_t>(s.style.font_weight));
    hash_combine(h, s.style.line_height.has_value() ? float_bits(*s.style.line_height) : 0ULL);
    hash_combine(h, hash_bytes(s.style.font_family));
  }
  return h;
}

const std::string& PangoTextEngine::describe_font_cached(PangoFont* font) {
  auto it = font_desc_cache_.find(font);
  if (it != font_desc_cache_.end()) return it->second;

  std::string desc_str;
  if (font) {
    PangoFontDescription* desc = pango_font_describe_with_absolute_size(font);
    if (desc) {
      char* s = pango_font_description_to_string(desc);
      if (s) {
        desc_str = s;
        g_free(s);
      }
      pango_font_description_free(desc);
    }
  }
  auto [inserted, _] = font_desc_cache_.emplace(font, std::move(desc_str));
  return inserted->second;
}

std::vector<GlyphRun> PangoTextEngine::extract_glyph_runs(PangoLayout* layout,
                                                          const AttributedText& text) {
  std::vector<GlyphRun> out;
  if (text.spans.empty()) return out;

  const bool single_span = (text.spans.size() == 1);
  std::vector<uint32_t> span_ends;
  if (!single_span) {
    span_ends.reserve(text.spans.size());
    uint32_t acc = 0;
    for (const auto& s : text.spans) {
      acc += static_cast<uint32_t>(s.text.size());
      span_ends.push_back(acc);
    }
  }

  auto find_span = [&](uint32_t byte_offset) -> uint32_t {
    if (single_span) return 0;
    auto it = std::upper_bound(span_ends.begin(), span_ends.end(), byte_offset);
    if (it == span_ends.end()) return static_cast<uint32_t>(span_ends.size() - 1);
    return static_cast<uint32_t>(std::distance(span_ends.begin(), it));
  };

  constexpr float kInvScale = 1.0f / static_cast<float>(PANGO_SCALE);
  PangoLayoutIter* iter = pango_layout_get_iter(layout);
  if (!iter) return out;

  do {
    int baseline_pu = pango_layout_iter_get_baseline(iter);
    PangoRectangle line_logical{};
    pango_layout_iter_get_line_extents(iter, nullptr, &line_logical);
    PangoLayoutLine* line = pango_layout_iter_get_line_readonly(iter);
    if (!line) continue;

    float pen_x_pu = static_cast<float>(line_logical.x);
    float baseline_y = static_cast<float>(baseline_pu) * kInvScale;

    for (GSList* l = line->runs; l != nullptr; l = l->next) {
      auto* run = static_cast<PangoLayoutRun*>(l->data);
      if (!run || !run->item || !run->glyphs || run->glyphs->num_glyphs <= 0) continue;

      PangoItem* item = run->item;
      PangoGlyphString* gs = run->glyphs;
      const std::string& font_desc = describe_font_cached(item->analysis.font);

      int i = 0;
      while (i < gs->num_glyphs) {
        uint32_t sidx = single_span
                            ? 0
                            : find_span(static_cast<uint32_t>(
                                  std::max(0, item->offset + gs->log_clusters[i])));

        GlyphRun gr;
        gr.font_desc = font_desc;
        gr.x = pen_x_pu * kInvScale;
        gr.y = baseline_y;
        gr.span_index = sidx;
        gr.color = text.spans[sidx].style.color;
        gr.glyphs.reserve(static_cast<size_t>(gs->num_glyphs - i));

        bool has_visible_glyph = false;
        while (i < gs->num_glyphs) {
          uint32_t cur_sidx = single_span
                                  ? 0
                                  : find_span(static_cast<uint32_t>(
                                        std::max(0, item->offset + gs->log_clusters[i])));
          if (cur_sidx != sidx) break;

          const PangoGlyphInfo& pgi = gs->glyphs[i];
          GlyphInfo gi;
          gi.glyph = pgi.glyph;
          gi.width = pgi.geometry.width;
          gi.x_offset = pgi.geometry.x_offset;
          gi.y_offset = pgi.geometry.y_offset;
          gi.span_index = sidx;
          gi.is_cluster_start = (pgi.attr.is_cluster_start != 0);
          gi.is_color = (pgi.attr.is_color != 0);
          if (gi.glyph != kGlyphEmpty) has_visible_glyph = true;

          pen_x_pu += static_cast<float>(pgi.geometry.width);
          gr.glyphs.push_back(gi);
          ++i;
        }

        if (has_visible_glyph && !gr.glyphs.empty()) {
          out.push_back(std::move(gr));
        }
      }
    }
  } while (pango_layout_iter_next_line(iter));

  pango_layout_iter_free(iter);
  return out;
}

Size PangoTextEngine::measure(const AttributedText& text, Points max_width) {
  if (text.empty()) {
    return Size{0.0f, 0.0f};
  }

  Points norm_w = (max_width > 0.0f && std::isfinite(max_width)) ? max_width : 0.0f;
  MeasureKey key{hash_text_metrics(text), quantize_width(norm_w)};

  if (auto it = measure_cache_.find(key); it != measure_cache_.end()) {
    if (it->second.text.metrics_equal(text)) {
      return it->second.size;
    }
  }

  // Allocate/reuse next slot in the 64-entry PangoLayout ring so layout() right after measure()
  // finds the already-shaped PangoLayout with ZERO second shaping!
  auto& slot = layout_ring_[ring_cursor_];
  ring_cursor_ = (ring_cursor_ + 1) % kLayoutRingSize;
  if (!slot.layout) {
    slot.layout = pango_layout_new(context_);
  }

  configure_fast(slot.layout, text, norm_w);

  PangoRectangle logical{};
  pango_layout_get_pixel_extents(slot.layout, nullptr, &logical);

  Size result{
      static_cast<Points>(std::max(0, logical.width)),
      static_cast<Points>(std::max(0, logical.height)),
  };

  slot.key = key;
  slot.text = text;
  slot.size = result;
  slot.valid = true;

  if (measure_cache_.size() >= kMaxMeasureCacheEntries) {
    measure_cache_.clear();
  }
  measure_cache_.emplace(key, MeasureEntry{text, result});
  return result;
}

std::shared_ptr<const PreparedText> PangoTextEngine::layout(const AttributedText& text,
                                                            Points width,
                                                            Points height) {
  auto prepared = std::make_shared<PreparedText>();
  prepared->content = text;
  prepared->wrap_width = width;
  prepared->measured_size = Size{width, height};
  prepared->has_shaped_runs = true;

  if (text.empty()) {
    return prepared;
  }

  Points norm_w = (width > 0.0f && std::isfinite(width)) ? width : 0.0f;
  MeasureKey key{hash_text_metrics(text), quantize_width(norm_w)};

  // 1. O(1) shaped-run cache hit
  if (auto it = shaped_cache_.find(key); it != shaped_cache_.end()) {
    if (it->second.text.metrics_equal(text)) {
      prepared->runs = it->second.runs;
      for (auto& r : prepared->runs) {
        if (r.span_index < text.spans.size()) {
          r.color = text.spans[r.span_index].style.color;
        }
      }
      return prepared;
    }
  }

  // 2. Check the 64-slot recently-measured PangoLayout ring -> ZERO second Pango shaping!
  PangoLayout* ready_layout = nullptr;
  for (size_t i = 0; i < kLayoutRingSize; ++i) {
    auto& slot = layout_ring_[i];
    if (!slot.valid || slot.key.metric_hash != key.metric_hash) continue;
    bool width_ok = (slot.key.width_q == key.width_q) ||
                    (slot.key.width_q == 0 && norm_w >= slot.size.width &&
                     text.align == TextAlign::Left) ||
                    (slot.key.width_q > 0 && norm_w >= slot.size.width &&
                     slot.size.width < (static_cast<float>(slot.key.width_q) / 100.0f - 1.0f) &&
                     text.align == TextAlign::Left);
    if (width_ok && slot.text.metrics_equal(text)) {
      ready_layout = slot.layout;
      break;
    }
  }

  if (!ready_layout) {
    auto& slot = layout_ring_[ring_cursor_];
    ring_cursor_ = (ring_cursor_ + 1) % kLayoutRingSize;
    if (!slot.layout) {
      slot.layout = pango_layout_new(context_);
    }
    configure_fast(slot.layout, text, norm_w);
    PangoRectangle logical{};
    pango_layout_get_pixel_extents(slot.layout, nullptr, &logical);
    slot.key = key;
    slot.text = text;
    slot.size = Size{static_cast<Points>(std::max(0, logical.width)),
                     static_cast<Points>(std::max(0, logical.height))};
    slot.valid = true;
    ready_layout = slot.layout;
  }

  prepared->runs = extract_glyph_runs(ready_layout, text);

  if (shaped_cache_.size() >= kMaxShapedCacheEntries) {
    shaped_cache_.clear();
  }
  shaped_cache_.emplace(key, ShapedEntry{text, Size{width, height}, prepared->runs});
  return prepared;
}

}  // namespace cppsh::linux_platform
