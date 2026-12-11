#include "cppsh/platform/linux/pango_text.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace cppsh::linux_platform {

namespace {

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

}  // namespace

void configure_pango_layout(PangoLayout* layout, const AttributedText& text, Points max_width) {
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

    insert_attr(pango_attr_foreground_new(to_u16_color(span.style.color.r),
                                          to_u16_color(span.style.color.g),
                                          to_u16_color(span.style.color.b)));
    if (span.style.color.a < 1.0f) {
      insert_attr(pango_attr_foreground_alpha_new(to_u16_color(span.style.color.a)));
    }
  }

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
}

PangoTextEngine::~PangoTextEngine() {
  if (context_) {
    g_object_unref(context_);
    context_ = nullptr;
  }
  if (font_map_) {
    g_object_unref(font_map_);
    font_map_ = nullptr;
  }
}

Size PangoTextEngine::measure(const AttributedText& text, Points max_width) {
  if (text.empty()) {
    return Size{0.0f, 0.0f};
  }

  Points norm_w = (max_width > 0.0f && std::isfinite(max_width)) ? max_width : 0.0f;
  for (const auto& entry : cache_) {
    if (std::fabs(entry.max_width - norm_w) <= 0.01f && entry.text == text) {
      return entry.size;
    }
  }

  PangoLayout* layout = pango_layout_new(context_);
  configure_pango_layout(layout, text, norm_w);

  PangoRectangle logical{};
  pango_layout_get_pixel_extents(layout, nullptr, &logical);
  g_object_unref(layout);

  Size result{
      static_cast<Points>(std::max(0, logical.width)),
      static_cast<Points>(std::max(0, logical.height)),
  };

  if (cache_.size() >= 256) {
    cache_.erase(cache_.begin(), cache_.begin() + 64);
  }
  cache_.push_back(CacheEntry{text, norm_w, result});
  return result;
}

}  // namespace cppsh::linux_platform
