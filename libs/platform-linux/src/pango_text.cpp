#include "cppsh/platform/linux/pango_text.hpp"

#include <fontconfig/fontconfig.h>
#include <pango/pangofc-fontmap.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include <sys/mman.h>
#include <unistd.h>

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

PangoStyle to_pango_style(FontStyle s) noexcept {
  switch (s) {
    case FontStyle::Normal:
      return PANGO_STYLE_NORMAL;
    case FontStyle::Italic:
      return PANGO_STYLE_ITALIC;
  }
  return PANGO_STYLE_NORMAL;
}

PangoEllipsizeMode to_pango_ellipsize(EllipsizeMode m) noexcept {
  switch (m) {
    case EllipsizeMode::Tail:
      return PANGO_ELLIPSIZE_END;
    case EllipsizeMode::Middle:
      return PANGO_ELLIPSIZE_MIDDLE;
    case EllipsizeMode::Start:
      return PANGO_ELLIPSIZE_START;
    case EllipsizeMode::Clip:
      return PANGO_ELLIPSIZE_NONE;
  }
  return PANGO_ELLIPSIZE_END;
}

void apply_pango_clamping(PangoLayout* layout, const AttributedText& text) noexcept {
  if (text.number_of_lines > 0 && text.ellipsize_mode != EllipsizeMode::Clip) {
    pango_layout_set_ellipsize(layout, to_pango_ellipsize(text.ellipsize_mode));
    pango_layout_set_height(layout, -text.number_of_lines);
  } else {
    if (pango_layout_get_ellipsize(layout) != PANGO_ELLIPSIZE_NONE) {
      pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    }
    if (pango_layout_get_height(layout) != -1) {
      pango_layout_set_height(layout, -1);
    }
  }
}

Size measure_pango_layout(PangoLayout* layout, const AttributedText& text) noexcept {
  if (text.number_of_lines <= 0 || pango_layout_get_line_count(layout) <= text.number_of_lines) {
    PangoRectangle logical{};
    pango_layout_get_pixel_extents(layout, nullptr, &logical);
    return Size{
        static_cast<Points>(std::max(0, logical.width)),
        static_cast<Points>(std::max(0, logical.height)),
    };
  }
  PangoLayoutIter* iter = pango_layout_get_iter(layout);
  if (!iter) return Size{0.0f, 0.0f};
  int max_w_pu = 0;
  int max_bottom_pu = 0;
  int line_idx = 0;
  do {
    PangoRectangle line_logical{};
    pango_layout_iter_get_line_extents(iter, nullptr, &line_logical);
    max_w_pu = std::max(max_w_pu, line_logical.width);
    max_bottom_pu = std::max(max_bottom_pu, line_logical.y + line_logical.height);
    ++line_idx;
  } while (line_idx < text.number_of_lines && pango_layout_iter_next_line(iter));
  pango_layout_iter_free(iter);
  constexpr Points kInvScale = 1.0f / static_cast<Points>(PANGO_SCALE);
  return Size{
      std::ceil(static_cast<Points>(std::max(0, max_w_pu)) * kInvScale),
      std::ceil(static_cast<Points>(std::max(0, max_bottom_pu)) * kInvScale),
  };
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

  for (size_t si = 0; si < text.spans.size(); ++si) {
    const auto& span = text.spans[si];
    const bool is_last_span = (si + 1 == text.spans.size());
    guint start = static_cast<guint>(full_text.size());
    full_text += span.text;
    guint end = static_cast<guint>(full_text.size());
    if (start == end) continue;
    guint metric_end = is_last_span ? PANGO_ATTR_INDEX_TO_TEXT_END : end;

    auto insert_attr = [&](PangoAttribute* attr, guint attr_end) {
      attr->start_index = start;
      attr->end_index = attr_end;
      pango_attr_list_insert(attrs, attr);
    };

    insert_attr(
        pango_attr_size_new_absolute(
            static_cast<int>(std::lround(span.style.font_size * static_cast<float>(PANGO_SCALE)))),
        metric_end);
    insert_attr(pango_attr_weight_new(to_pango_weight(span.style.font_weight)), metric_end);
    if (span.style.font_style != FontStyle::Normal) {
      insert_attr(pango_attr_style_new(to_pango_style(span.style.font_style)), metric_end);
    }
    if (span.style.font_variant == FontVariant::TabularNums) {
      insert_attr(pango_attr_font_features_new("tnum=1"), metric_end);
    }
    if (span.style.letter_spacing != 0.0f) {
      insert_attr(pango_attr_letter_spacing_new(static_cast<int>(
                      std::lround(span.style.letter_spacing * static_cast<float>(PANGO_SCALE)))),
                  metric_end);
    }

    if (!span.style.font_family.empty()) {
      insert_attr(pango_attr_family_new(span.style.font_family.c_str()), metric_end);
    } else {
      insert_attr(pango_attr_family_new("Sans"), metric_end);
    }

    if (span.style.line_height.has_value() && *span.style.line_height > 0.0f) {
      insert_attr(pango_attr_line_height_new_absolute(static_cast<int>(
                      std::lround(*span.style.line_height * static_cast<float>(PANGO_SCALE)))),
                  metric_end);
    }

    if (include_colors) {
      insert_attr(pango_attr_foreground_new(to_u16_color(span.style.color.r),
                                            to_u16_color(span.style.color.g),
                                            to_u16_color(span.style.color.b)),
                  end);
      if (span.style.color.a < 1.0f) {
        insert_attr(pango_attr_foreground_alpha_new(to_u16_color(span.style.color.a)), end);
      }
      if (!span.style.background_color.is_transparent()) {
        insert_attr(pango_attr_background_new(to_u16_color(span.style.background_color.r),
                                              to_u16_color(span.style.background_color.g),
                                              to_u16_color(span.style.background_color.b)),
                    end);
        if (span.style.background_color.a < 1.0f) {
          insert_attr(
              pango_attr_background_alpha_new(to_u16_color(span.style.background_color.a)), end);
        }
      }
      if (span.style.text_decoration_line == TextDecorationLine::Underline ||
          span.style.text_decoration_line == TextDecorationLine::UnderlineLineThrough) {
        insert_attr(pango_attr_underline_new(PANGO_UNDERLINE_SINGLE), end);
      }
      if (span.style.text_decoration_line == TextDecorationLine::LineThrough ||
          span.style.text_decoration_line == TextDecorationLine::UnderlineLineThrough) {
        insert_attr(pango_attr_strikethrough_new(TRUE), end);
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
  apply_pango_clamping(layout, text);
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
  last_font_ = nullptr;
  last_font_info_ = nullptr;
  font_info_cache_.clear();
  for (auto& entry : font_desc_objs_) {
    if (entry.desc) pango_font_description_free(entry.desc);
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
  for (int fd : app_font_fds_) ::close(fd);
  app_font_fds_.clear();
}

void PangoTextEngine::set_scale_factor(float /*scale*/) {}

int write_memfd_font(std::string_view name, std::span<const uint8_t> bytes) {
  if (bytes.empty()) return -1;
  // Keep memfd names short (kernel limit is 249 bytes) and deterministic per font name.
  uint64_t h = 1469598103934665603ULL;
  for (unsigned char c : name) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  char fd_name[64];
  std::snprintf(fd_name, sizeof(fd_name), "cppsh-font-%016llx",
                static_cast<unsigned long long>(h));
  int fd = ::memfd_create(fd_name, MFD_CLOEXEC);
  if (fd < 0) return -1;
  size_t written = 0;
  while (written < bytes.size()) {
    ssize_t n = ::write(fd, bytes.data() + written, bytes.size() - written);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      ::close(fd);
      return -1;
    }
    written += static_cast<size_t>(n);
  }
  return fd;
}

bool register_font_files_on_pango_map(PangoFontMap* map, const std::vector<std::string>& paths) {
  if (!map || paths.empty() || !PANGO_IS_FC_FONT_MAP(map)) return false;
  FcConfig* cfg = FcConfigCreate();
  if (!cfg) return false;
  // Load the default system configuration first so system fallback fonts stay available.
  FcConfigParseAndLoad(cfg, nullptr, FcTrue);
  bool ok = true;
  for (const auto& path : paths) {
    if (FcConfigAppFontAddFile(cfg, reinterpret_cast<const FcChar8*>(path.c_str())) != FcTrue) {
      ok = false;
      break;
    }
  }
  if (ok) {
    pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(map), cfg);
    pango_fc_font_map_config_changed(PANGO_FC_FONT_MAP(map));
  }
  FcConfigDestroy(cfg);
  return ok;
}

bool register_font_bytes_on_pango_map(
    PangoFontMap* map,
    const std::vector<std::pair<std::string, std::span<const uint8_t>>>& fonts,
    std::vector<int>& out_fds) {
  if (fonts.empty()) return true;
  std::vector<int> new_fds;
  std::vector<std::string> paths;
  for (const auto& [name, bytes] : fonts) {
    int fd = write_memfd_font(name, bytes);
    if (fd < 0) {
      for (int f : new_fds) ::close(f);
      return false;
    }
    new_fds.push_back(fd);
    paths.push_back("/proc/self/fd/" + std::to_string(fd));
  }
  if (!register_font_files_on_pango_map(map, paths)) {
    for (int f : new_fds) ::close(f);
    return false;
  }
  out_fds.insert(out_fds.end(), new_fds.begin(), new_fds.end());
  return true;
}

bool PangoTextEngine::register_fonts(
    const std::vector<std::pair<std::string, std::span<const uint8_t>>>& fonts) {
  if (fonts.empty()) return true;
  if (!register_font_bytes_on_pango_map(font_map_, fonts, app_font_fds_)) return false;
  if (context_) pango_context_changed(context_);
  measure_cache_.clear();
  shaped_cache_.clear();
  font_info_cache_.clear();
  last_font_ = nullptr;
  last_font_info_ = nullptr;
  for (auto& slot : layout_ring_) slot.valid = false;
  return true;
}

PangoFontDescription* PangoTextEngine::get_font_desc(const TextStyle& style) {
  const int32_t size_pu =
      static_cast<int32_t>(std::lround(style.font_size * static_cast<float>(PANGO_SCALE)));
  for (const auto& entry : font_desc_objs_) {
    if (entry.size_pu == size_pu && entry.weight == style.font_weight &&
        entry.style == style.font_style && entry.family == style.font_family) {
      return entry.desc;
    }
  }
  PangoFontDescription* desc = pango_font_description_new();
  pango_font_description_set_family(
      desc, style.font_family.empty() ? "Sans" : style.font_family.c_str());
  pango_font_description_set_weight(desc, to_pango_weight(style.font_weight));
  pango_font_description_set_style(desc, to_pango_style(style.font_style));
  pango_font_description_set_absolute_size(desc, static_cast<double>(size_pu));
  font_desc_objs_.push_back(
      FontDescEntry{style.font_family, size_pu, style.font_weight, style.font_style, desc});
  return desc;
}

void PangoTextEngine::configure_fast(LayoutSlot& slot,
                                     const AttributedText& text,
                                     Points max_width) {
  PangoLayout* layout = slot.layout;
  const bool want_clamping =
      (text.number_of_lines > 0 && text.ellipsize_mode != EllipsizeMode::Clip);
  const int target_width_pu =
      (max_width > 0.0f && std::isfinite(max_width))
          ? static_cast<int>(std::ceil(max_width * static_cast<float>(PANGO_SCALE)))
          : -1;
  // Fast path: 99% of texts have 1 span, no explicit line_height, no letter_spacing, and normal font_variant -> ZERO PangoAttrList allocs!
  if (text.spans.size() == 1 && !text.spans[0].style.line_height.has_value() &&
      text.spans[0].style.letter_spacing == 0.0f &&
      text.spans[0].style.font_variant == FontVariant::Normal) {
    const auto& span = text.spans[0];
    if (slot.has_attrs) {
      pango_layout_set_attributes(layout, nullptr);
      slot.has_attrs = false;
    }
    PangoFontDescription* desc = get_font_desc(span.style);
    if (slot.last_font_desc != desc) {
      pango_layout_set_font_description(layout, desc);
      slot.last_font_desc = desc;
    }
    pango_layout_set_text(layout, span.text.data(), static_cast<int>(span.text.size()));
    if (slot.last_align != text.align) {
      pango_layout_set_alignment(layout, to_pango_align(text.align));
      slot.last_align = text.align;
    }
    if (!slot.wrap_initialized) {
      pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
      slot.wrap_initialized = true;
    }
    if (slot.last_width_pu != target_width_pu) {
      pango_layout_set_width(layout, target_width_pu);
      slot.last_width_pu = target_width_pu;
    }
    if (want_clamping || slot.has_clamping) {
      apply_pango_clamping(layout, text);
      slot.has_clamping = want_clamping;
    }
    return;
  }
  configure_pango_layout(layout, text, max_width, /*include_colors=*/false);
  slot.has_attrs = true;
  slot.last_font_desc = nullptr;
  slot.last_align = text.align;
  slot.wrap_initialized = true;
  slot.last_width_pu = target_width_pu;
  slot.has_clamping = want_clamping;
}

uint64_t PangoTextEngine::hash_text_metrics(const AttributedText& text) noexcept {
  uint64_t h = static_cast<uint64_t>(text.align) + 1;
  hash_combine(h, static_cast<uint64_t>(text.number_of_lines));
  hash_combine(h, static_cast<uint64_t>(text.ellipsize_mode));
  hash_combine(h, text.spans.size());
  for (const auto& s : text.spans) {
    hash_combine(h, hash_bytes(s.text));
    hash_combine(h, float_bits(s.style.font_size));
    hash_combine(h, static_cast<uint64_t>(s.style.font_weight));
    hash_combine(h, static_cast<uint64_t>(s.style.font_style));
    hash_combine(h, static_cast<uint64_t>(s.style.font_variant));
    hash_combine(h, float_bits(s.style.letter_spacing));
    hash_combine(h, s.style.line_height.has_value() ? float_bits(*s.style.line_height) : 0ULL);
    hash_combine(h, hash_bytes(s.style.font_family));
  }
  return h;
}

const PangoTextEngine::FontInfo& PangoTextEngine::get_font_info_cached(PangoFont* font) {
  if (font && font == last_font_ && last_font_info_) {
    return *last_font_info_;
  }
  auto it = font_info_cache_.find(font);
  if (it != font_info_cache_.end()) {
    last_font_ = font;
    last_font_info_ = &it->second;
    return it->second;
  }

  FontInfo info;
  if (font) {
    PangoFontDescription* desc = pango_font_describe_with_absolute_size(font);
    if (desc) {
      char* s = pango_font_description_to_string(desc);
      if (s) {
        info.desc = s;
        g_free(s);
      }
      pango_font_description_free(desc);
    }
    PangoFontMetrics* m = pango_font_get_metrics(font, nullptr);
    if (m) {
      constexpr float kInvScale = 1.0f / static_cast<float>(PANGO_SCALE);
      info.metrics.underline_offset =
          -static_cast<float>(pango_font_metrics_get_underline_position(m)) * kInvScale;
      info.metrics.underline_thickness = std::max(
          1.0f, static_cast<float>(pango_font_metrics_get_underline_thickness(m)) * kInvScale);
      info.metrics.strikethrough_offset =
          -static_cast<float>(pango_font_metrics_get_strikethrough_position(m)) * kInvScale;
      info.metrics.strikethrough_thickness = std::max(
          1.0f, static_cast<float>(pango_font_metrics_get_strikethrough_thickness(m)) * kInvScale);
      pango_font_metrics_unref(m);
    }
  }
  auto [inserted, _] = font_info_cache_.emplace(font, std::move(info));
  last_font_ = font;
  last_font_info_ = &inserted->second;
  return inserted->second;
}

std::vector<GlyphRun> PangoTextEngine::extract_glyph_runs(PangoLayout* layout,
                                                          const AttributedText& text,
                                                          bool include_selection_geometry,
                                                          std::vector<TextLine>& out_lines,
                                                          std::vector<TextCluster>& out_clusters,
                                                          uint32_t& out_text_byte_len,
                                                          uint32_t& out_line_count,
                                                          bool& out_truncated) {
  std::vector<GlyphRun> out;
  out_lines.clear();
  out_clusters.clear();
  out_text_byte_len = 0;
  out_line_count = 0;
  out_truncated = false;
  if (text.spans.empty()) return out;

  uint32_t plain_len = 0;
  for (const auto& s : text.spans) plain_len += static_cast<uint32_t>(s.text.size());
  out_text_byte_len = plain_len;

  int max_lines = INT_MAX;
  if (text.number_of_lines > 0) {
    int total_lines = pango_layout_get_line_count(layout);
    max_lines = text.number_of_lines;
    out_truncated = (pango_layout_is_ellipsized(layout) != FALSE) ||
                    (total_lines > text.number_of_lines);
    if (include_selection_geometry) {
      out_lines.reserve(static_cast<size_t>(std::max(0, std::min(total_lines, max_lines))));
    }
  } else if (include_selection_geometry) {
    int total_lines = pango_layout_get_line_count(layout);
    out_lines.reserve(static_cast<size_t>(std::max(0, total_lines)));
  }
  if (include_selection_geometry) {
    out_clusters.reserve(plain_len);
  }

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

  // Fast path: single-line left-aligned LTR non-selectable text avoids allocating a PangoLayoutIter.
  if (!include_selection_geometry && text.align == TextAlign::Left && max_lines >= 1) {
    GSList* pango_lines = pango_layout_get_lines_readonly(layout);
    if (pango_lines != nullptr && pango_lines->next == nullptr) {
      auto* line = static_cast<PangoLayoutLine*>(pango_lines->data);
      if (line && line->resolved_dir == PANGO_DIRECTION_LTR) {
        float pen_x_pu = 0.0f;
        float baseline_y = static_cast<float>(pango_layout_get_baseline(layout)) * kInvScale;
        float line_y = 0.0f;
        float line_h = 0.0f;
        bool need_line_h = false;
        for (const auto& s : text.spans) {
          if (!s.style.background_color.is_transparent()) {
            need_line_h = true;
            break;
          }
        }
        if (need_line_h) {
          PangoRectangle line_logical{};
          pango_layout_line_get_extents(line, nullptr, &line_logical);
          line_h = static_cast<float>(line_logical.height) * kInvScale;
        }
        out.reserve(1);
        for (GSList* l = line->runs; l != nullptr; l = l->next) {
          auto* run = static_cast<PangoLayoutRun*>(l->data);
          if (!run || !run->item || !run->glyphs || run->glyphs->num_glyphs <= 0) continue;
          PangoItem* item = run->item;
          PangoGlyphString* gs = run->glyphs;
          const FontInfo& finfo = get_font_info_cached(item->analysis.font);
          const std::string& font_desc = finfo.desc;
          const FontMetricsInfo& fm = finfo.metrics;
          int i = 0;
          while (i < gs->num_glyphs) {
            uint32_t sidx = single_span
                                ? 0
                                : find_span(static_cast<uint32_t>(
                                      std::max(0, item->offset + gs->log_clusters[i])));
            const auto& span_style = text.spans[sidx].style;
            GlyphRun gr;
            gr.font_desc = font_desc;
            gr.x = pen_x_pu * kInvScale;
            gr.y = baseline_y;
            gr.line_y = line_y;
            gr.line_height = line_h;
            gr.underline_y = baseline_y + fm.underline_offset;
            gr.underline_thickness = fm.underline_thickness;
            gr.strikethrough_y = baseline_y + fm.strikethrough_offset;
            gr.strikethrough_thickness = fm.strikethrough_thickness;
            gr.span_index = sidx;
            gr.color = span_style.color;
            gr.background_color = span_style.background_color;
            gr.bg_padding_x = span_style.bg_padding_x;
            gr.bg_radius = span_style.bg_radius;
            gr.decoration = span_style.text_decoration_line;
            gr.glyphs.reserve(static_cast<size_t>(gs->num_glyphs - i));

            float run_start_pu = pen_x_pu;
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
            gr.width = (pen_x_pu - run_start_pu) * kInvScale;
            gr.has_visible_glyphs = has_visible_glyph;
            if (!gr.glyphs.empty() && (has_visible_glyph || gr.width > 0.0f)) {
              out.push_back(std::move(gr));
            }
          }
        }
        out_line_count = 1;
        return out;
      }
    }
  }

  PangoLayoutIter* iter = pango_layout_get_iter(layout);
  if (!iter) return out;

  int line_idx = 0;
  do {
    if (line_idx >= max_lines) break;
    ++line_idx;

    int baseline_pu = pango_layout_iter_get_baseline(iter);
    PangoRectangle line_logical{};
    pango_layout_iter_get_line_extents(iter, nullptr, &line_logical);
    PangoLayoutLine* line = pango_layout_iter_get_line_readonly(iter);
    if (!line) continue;

    float pen_x_pu = static_cast<float>(line_logical.x);
    float baseline_y = static_cast<float>(baseline_pu) * kInvScale;
    float line_y = static_cast<float>(line_logical.y) * kInvScale;
    float line_h = static_cast<float>(line_logical.height) * kInvScale;

    TextLine tline;
    if (include_selection_geometry) {
      tline.byte_start =
          std::min<uint32_t>(plain_len, static_cast<uint32_t>(std::max(0, line->start_index)));
      tline.byte_end = std::min<uint32_t>(
          plain_len, static_cast<uint32_t>(std::max(0, line->start_index + line->length)));
      tline.x = static_cast<Points>(line_logical.x) * kInvScale;
      tline.y = line_y;
      tline.width = static_cast<Points>(std::max(0, line_logical.width)) * kInvScale;
      tline.height = line_h;
      tline.cluster_start = static_cast<uint32_t>(out_clusters.size());
    }

    for (GSList* l = line->runs; l != nullptr; l = l->next) {
      auto* run = static_cast<PangoLayoutRun*>(l->data);
      if (!run || !run->item || !run->glyphs || run->glyphs->num_glyphs <= 0) continue;

      PangoItem* item = run->item;
      PangoGlyphString* gs = run->glyphs;
      const FontInfo& finfo = get_font_info_cached(item->analysis.font);
      const std::string& font_desc = finfo.desc;
      const FontMetricsInfo& fm = finfo.metrics;

      // Extract cluster geometry only for selectable text / editable inputs (zero overhead for <List> rows)
      if (include_selection_geometry) {
        const bool is_rtl = (item->analysis.level & 1) != 0;
        const uint32_t item_end = std::min<uint32_t>(
            plain_len, static_cast<uint32_t>(std::max(0, item->offset + item->length)));
        float cx_pu = pen_x_pu;
        int g = 0;
        while (g < gs->num_glyphs) {
          int log_c = gs->log_clusters[g];
          float c_start_pu = cx_pu;
          int g_end = g;
          while (g_end < gs->num_glyphs && gs->log_clusters[g_end] == log_c) {
            cx_pu += static_cast<float>(gs->glyphs[g_end].geometry.width);
            ++g_end;
          }
          uint32_t cb_start = std::min<uint32_t>(
              plain_len, static_cast<uint32_t>(std::max(0, item->offset + log_c)));
          uint32_t cb_end = item_end;
          if (!is_rtl) {
            if (g_end < gs->num_glyphs) {
              cb_end = std::min<uint32_t>(
                  plain_len,
                  static_cast<uint32_t>(std::max(0, item->offset + gs->log_clusters[g_end])));
            }
          } else {
            if (g > 0) {
              cb_end = std::min<uint32_t>(
                  plain_len,
                  static_cast<uint32_t>(std::max(0, item->offset + gs->log_clusters[g - 1])));
            }
          }
          if (cb_end < cb_start) std::swap(cb_start, cb_end);
          if (cb_end > cb_start) {
            out_clusters.push_back(TextCluster{
                cb_start,
                cb_end,
                c_start_pu * kInvScale,
                std::max(0.0f, (cx_pu - c_start_pu) * kInvScale),
                is_rtl,
            });
            tline.byte_start = std::min(tline.byte_start, cb_start);
            tline.byte_end = std::max(tline.byte_end, cb_end);
          }
          g = g_end;
        }
      }

      int i = 0;
      while (i < gs->num_glyphs) {
        uint32_t sidx = single_span
                            ? 0
                            : find_span(static_cast<uint32_t>(
                                  std::max(0, item->offset + gs->log_clusters[i])));

        const auto& span_style = text.spans[sidx].style;
        GlyphRun gr;
        gr.font_desc = font_desc;
        gr.x = pen_x_pu * kInvScale;
        gr.y = baseline_y;
        gr.line_y = line_y;
        gr.line_height = line_h;
        gr.underline_y = baseline_y + fm.underline_offset;
        gr.underline_thickness = fm.underline_thickness;
        gr.strikethrough_y = baseline_y + fm.strikethrough_offset;
        gr.strikethrough_thickness = fm.strikethrough_thickness;
        gr.span_index = sidx;
        gr.color = span_style.color;
        gr.background_color = span_style.background_color;
        gr.bg_padding_x = span_style.bg_padding_x;
        gr.bg_radius = span_style.bg_radius;
        gr.decoration = span_style.text_decoration_line;
        gr.glyphs.reserve(static_cast<size_t>(gs->num_glyphs - i));

        float run_start_pu = pen_x_pu;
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

        gr.width = (pen_x_pu - run_start_pu) * kInvScale;
        gr.has_visible_glyphs = has_visible_glyph;
        if (!gr.glyphs.empty() && (has_visible_glyph || gr.width > 0.0f)) {
          out.push_back(std::move(gr));
        }
      }
    }

    if (include_selection_geometry) {
      tline.cluster_count = static_cast<uint32_t>(out_clusters.size()) - tline.cluster_start;
      out_lines.push_back(tline);
    }
  } while (line_idx < max_lines && pango_layout_iter_next_line(iter));

  pango_layout_iter_free(iter);
  out_line_count = static_cast<uint32_t>(line_idx);
  return out;
}

std::vector<TextLineMetrics> PangoTextEngine::extract_line_metrics(PangoLayout* layout,
                                                                   const AttributedText& text) {
  std::vector<TextLineMetrics> out;
  const char* raw_text = pango_layout_get_text(layout);
  const size_t total_bytes = raw_text ? std::strlen(raw_text) : 0;

  int n_attrs = 0;
  const PangoLogAttr* log_attrs = pango_layout_get_log_attrs_readonly(layout, &n_attrs);

  // Build byte_offset -> char_index lookup table for grapheme-aware cursor stops.
  std::vector<int> byte_to_char;
  if (log_attrs && n_attrs > 0 && raw_text && total_bytes > 0) {
    byte_to_char.assign(total_bytes + 1, -1);
    int cidx = 0;
    size_t pos = 0;
    while (pos < total_bytes && cidx < n_attrs) {
      byte_to_char[pos] = cidx++;
      ++pos;
      while (pos < total_bytes && (static_cast<unsigned char>(raw_text[pos]) & 0xC0) == 0x80) {
        ++pos;
      }
    }
    if (cidx < n_attrs) {
      byte_to_char[total_bytes] = cidx;
    }
  }

  constexpr float kInvScale = 1.0f / static_cast<float>(PANGO_SCALE);
  int total_lines = pango_layout_get_line_count(layout);
  int max_lines = (text.number_of_lines > 0) ? text.number_of_lines : total_lines;
  out.reserve(static_cast<size_t>(std::max(1, max_lines)));

  PangoLayoutIter* iter = pango_layout_get_iter(layout);
  if (!iter) return out;

  int line_idx = 0;
  do {
    if (line_idx >= max_lines) break;
    ++line_idx;

    PangoRectangle line_logical{};
    pango_layout_iter_get_line_extents(iter, nullptr, &line_logical);
    PangoLayoutLine* line = pango_layout_iter_get_line_readonly(iter);
    if (!line) continue;

    TextLineMetrics lm;
    lm.start_byte = static_cast<uint32_t>(std::max(0, line->start_index));
    lm.end_byte = lm.start_byte + static_cast<uint32_t>(std::max(0, line->length));
    lm.x = static_cast<Points>(line_logical.x) * kInvScale;
    lm.y = static_cast<Points>(line_logical.y) * kInvScale;
    lm.width = static_cast<Points>(line_logical.width) * kInvScale;
    lm.height = static_cast<Points>(line_logical.height) * kInvScale;

    if (lm.start_byte == lm.end_byte || !raw_text) {
      lm.stops.push_back(CaretStop{lm.start_byte, lm.x});
    } else {
      uint32_t b = lm.start_byte;
      uint32_t last_char_start = lm.start_byte;
      while (b < lm.end_byte && b < total_bytes) {
        bool is_stop = (b == lm.start_byte);
        if (!is_stop) {
          if (!byte_to_char.empty() && b < byte_to_char.size() && byte_to_char[b] >= 0) {
            is_stop = (log_attrs[byte_to_char[b]].is_cursor_position != 0);
          } else {
            is_stop = true;
          }
        }
        if (is_stop) {
          int x_pu = 0;
          pango_layout_line_index_to_x(line, static_cast<int>(b), FALSE, &x_pu);
          lm.stops.push_back(CaretStop{b, lm.x + static_cast<Points>(x_pu) * kInvScale});
        }
        last_char_start = b;
        ++b;
        while (b < lm.end_byte && b < total_bytes &&
               (static_cast<unsigned char>(raw_text[b]) & 0xC0) == 0x80) {
          ++b;
        }
      }
      int x_end_pu = 0;
      pango_layout_line_index_to_x(line, static_cast<int>(last_char_start), TRUE, &x_end_pu);
      lm.stops.push_back(CaretStop{lm.end_byte, lm.x + static_cast<Points>(x_end_pu) * kInvScale});
    }

    out.push_back(std::move(lm));
  } while (line_idx < max_lines && pango_layout_iter_next_line(iter));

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

  configure_fast(slot, text, norm_w);

  Size result = measure_pango_layout(slot.layout, text);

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
                                                            Points height,
                                                            bool include_selection_geometry) {
  return layout_internal(text, width, height, include_selection_geometry, /*include_line_metrics=*/false);
}

std::shared_ptr<const PreparedText> PangoTextEngine::layout_with_metrics(const AttributedText& text,
                                                                         Points width,
                                                                         Points height) {
  return layout_internal(text, width, height, /*include_selection_geometry=*/true,
                         /*include_line_metrics=*/true);
}

namespace {

void refresh_span_metadata(PreparedText& prep, const AttributedText& text) {
  bool any_owner = false;
  uint32_t acc = 0;
  prep.span_ranges.clear();
  for (size_t i = 0; i < text.spans.size(); ++i) {
    if (i < prep.content.spans.size()) {
      prep.content.spans[i].owner_element = text.spans[i].owner_element;
    }
    uint32_t next = acc + static_cast<uint32_t>(text.spans[i].text.size());
    if (text.spans[i].owner_element != kInvalidNodeId) {
      any_owner = true;
      prep.span_ranges.push_back(TextSpanRange{acc, next, text.spans[i].owner_element});
    }
    acc = next;
  }
  if (!any_owner) prep.span_ranges.clear();
}

}  // namespace

std::shared_ptr<const PreparedText> PangoTextEngine::layout_internal(
    const AttributedText& text,
    Points width,
    Points height,
    bool include_selection_geometry,
    bool include_line_metrics) {
  if (text.empty()) {
    auto prepared = std::make_shared<PreparedText>();
    prepared->content = text;
    prepared->wrap_width = width;
    prepared->measured_size = Size{width, height};
    prepared->has_shaped_runs = true;
    prepared->has_selection_geometry = include_selection_geometry;
    prepared->has_line_metrics = include_line_metrics;
    return prepared;
  }

  Points norm_w = (width > 0.0f && std::isfinite(width)) ? width : 0.0f;
  MeasureKey key{hash_text_metrics(text), quantize_width(norm_w)};

  // 1. O(1) shaped-run cache hit (zero copies when colors/decorations & box match)
  if (auto it = shaped_cache_.find(key); it != shaped_cache_.end()) {
    const auto& cached = it->second.prepared;
    if (cached && cached->content.metrics_equal(text) &&
        (!include_selection_geometry || cached->has_selection_geometry) &&
        (!include_line_metrics || cached->has_line_metrics)) {
      bool visuals_equal = true;
      for (size_t si = 0; si < text.spans.size(); ++si) {
        const auto& a = cached->content.spans[si].style;
        const auto& b = text.spans[si].style;
        if (a.color != b.color || a.background_color != b.background_color ||
            a.text_decoration_line != b.text_decoration_line ||
            a.bg_padding_x != b.bg_padding_x || a.bg_radius != b.bg_radius) {
          visuals_equal = false;
          break;
        }
      }
      if (visuals_equal && cached->has_selection_geometry == include_selection_geometry &&
          cached->has_line_metrics == include_line_metrics &&
          std::fabs(cached->wrap_width - width) <= 0.01f &&
          std::fabs(cached->measured_size.width - width) <= 0.01f &&
          std::fabs(cached->measured_size.height - height) <= 0.01f) {
        bool owners_match = (cached->content.spans.size() == text.spans.size());
        if (owners_match) {
          for (size_t si = 0; si < text.spans.size(); ++si) {
            if (cached->content.spans[si].owner_element != text.spans[si].owner_element) {
              owners_match = false;
              break;
            }
          }
        }
        if (owners_match) return cached;
        auto refreshed = std::make_shared<PreparedText>(*cached);
        refresh_span_metadata(*refreshed, text);
        return refreshed;
      }

      auto prepared = std::make_shared<PreparedText>();
      prepared->content = text;
      prepared->wrap_width = width;
      prepared->measured_size = Size{width, height};
      prepared->has_shaped_runs = true;
      prepared->has_selection_geometry = include_selection_geometry;
      prepared->has_line_metrics = include_line_metrics;
      prepared->runs = cached->runs;
      if (include_selection_geometry) {
        prepared->lines = cached->lines;
        prepared->clusters = cached->clusters;
      }
      prepared->text_byte_len = cached->text_byte_len;
      prepared->line_count = cached->line_count;
      prepared->is_truncated = cached->is_truncated;
      if (include_line_metrics) {
        prepared->line_metrics = cached->line_metrics;
      }
      if (!visuals_equal) {
        for (auto& r : prepared->runs) {
          if (r.span_index < text.spans.size()) {
            const auto& st = text.spans[r.span_index].style;
            r.color = st.color;
            r.background_color = st.background_color;
            r.bg_padding_x = st.bg_padding_x;
            r.bg_radius = st.bg_radius;
            r.decoration = st.text_decoration_line;
          }
        }
      }
      refresh_span_metadata(*prepared, text);
      return prepared;
    }
  }

  auto prepared = std::make_shared<PreparedText>();
  prepared->content = text;
  prepared->wrap_width = width;
  prepared->measured_size = Size{width, height};
  prepared->has_shaped_runs = true;
  prepared->has_selection_geometry = include_selection_geometry;
  prepared->has_line_metrics = include_line_metrics;

  // 2. Check the 64-slot recently-measured PangoLayout ring (most-recent first) -> ZERO second shaping!
  PangoLayout* ready_layout = nullptr;
  for (size_t step = 1; step <= kLayoutRingSize; ++step) {
    size_t idx = (ring_cursor_ + kLayoutRingSize - step) % kLayoutRingSize;
    auto& slot = layout_ring_[idx];
    if (!slot.valid || slot.key.metric_hash != key.metric_hash) continue;
    bool width_ok = (slot.key.width_q == key.width_q) ||
                    (slot.key.width_q == 0 && norm_w >= slot.size.width &&
                     text.align == TextAlign::Left) ||
                    (text.number_of_lines <= 0 && slot.key.width_q > 0 &&
                     norm_w >= slot.size.width &&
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
    configure_fast(slot, text, norm_w);
    slot.key = key;
    slot.text = text;
    slot.size = measure_pango_layout(slot.layout, text);
    slot.valid = true;
    ready_layout = slot.layout;
  }

  prepared->runs = extract_glyph_runs(ready_layout,
                                      text,
                                      include_selection_geometry,
                                      prepared->lines,
                                      prepared->clusters,
                                      prepared->text_byte_len,
                                      prepared->line_count,
                                      prepared->is_truncated);
  if (include_line_metrics) {
    prepared->line_metrics = extract_line_metrics(ready_layout, text);
    if (!prepared->line_metrics.empty()) {
      prepared->line_count = static_cast<uint32_t>(prepared->line_metrics.size());
    }
  }
  refresh_span_metadata(*prepared, text);

  if (shaped_cache_.size() >= kMaxShapedCacheEntries) {
    shaped_cache_.clear();
  }
  shaped_cache_.insert_or_assign(key, ShapedEntry{prepared});
  return prepared;
}

}  // namespace cppsh::linux_platform
