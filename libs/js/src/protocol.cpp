#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>

namespace cppsh::detail {

namespace {

inline bool read_number(JSContext* ctx, JSValueConst val, double& out) noexcept {
  if (JS_IsNumber(val)) {
    return JS_ToFloat64(ctx, &out, val) == 0;
  }
  return false;
}

inline bool read_float(JSContext* ctx, JSValueConst val, float& out) noexcept {
  double d = 0.0;
  if (read_number(ctx, val, d)) {
    out = static_cast<float>(d);
    return true;
  }
  return false;
}

struct ScopedJsStr {
  JSContext* ctx = nullptr;
  const char* ptr = nullptr;
  size_t len = 0;

  ScopedJsStr(JSContext* c, JSValueConst val) : ctx(c) {
    if (JS_IsString(val)) {
      ptr = JS_ToCStringLen(c, &len, val);
    }
  }
  ~ScopedJsStr() {
    if (ptr) JS_FreeCString(ctx, ptr);
  }
  ScopedJsStr(const ScopedJsStr&) = delete;
  ScopedJsStr& operator=(const ScopedJsStr&) = delete;

  [[nodiscard]] explicit operator bool() const noexcept { return ptr != nullptr; }
  [[nodiscard]] std::string_view view() const noexcept {
    return ptr ? std::string_view(ptr, len) : std::string_view{};
  }
};

std::optional<Dimension> parse_dimension(JSContext* ctx, JSValueConst val) noexcept {
  double d = 0.0;
  if (read_number(ctx, val, d)) {
    return Dimension::points(static_cast<float>(d));
  }
  ScopedJsStr s(ctx, val);
  if (!s) return std::nullopt;
  std::string_view sv = s.view();
  if (sv == "auto") return Dimension::auto_dim();
  if (!sv.empty() && sv.back() == '%') {
    sv.remove_suffix(1);
    float pct = 0.0f;
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), pct);
    if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
      return Dimension::percent(pct);
    }
  }
  if (sv.ends_with("px")) {
    sv.remove_suffix(2);
    float px = 0.0f;
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), px);
    if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
      return Dimension::points(px);
    }
  }
  return std::nullopt;
}

std::optional<BoxShadow> parse_box_shadow_string(std::string_view sv) noexcept {
  // Format: [inset] <dx> <dy> [<blur> [<spread>]] <color>
  BoxShadow bs;
  float nums[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  int num_count = 0;

  auto skip_ws = [](std::string_view& s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  };

  while (!sv.empty()) {
    skip_ws(sv);
    if (sv.empty()) break;

    if (sv.starts_with("rgb(") || sv.starts_with("rgba(")) {
      auto close = sv.find(')');
      if (close == std::string_view::npos) break;
      if (auto c = Color::parse(sv.substr(0, close + 1))) {
        bs.color = *c;
      }
      sv.remove_prefix(close + 1);
      continue;
    }

    size_t sp = sv.find_first_of(" \t");
    std::string_view tok = (sp == std::string_view::npos) ? sv : sv.substr(0, sp);
    sv = (sp == std::string_view::npos) ? std::string_view{} : sv.substr(sp + 1);

    if (tok == "inset") {
      bs.inset = true;
      continue;
    }
    if (tok == "none") {
      return std::nullopt;
    }

    std::string_view num_part = tok;
    if (num_part.ends_with("px")) num_part.remove_suffix(2);
    float f = 0.0f;
    auto [ptr, ec] = std::from_chars(num_part.data(), num_part.data() + num_part.size(), f);
    if (ec == std::errc{} && ptr == num_part.data() + num_part.size() && num_count < 4) {
      nums[num_count++] = f;
    } else if (auto c = Color::parse(tok)) {
      bs.color = *c;
    }
  }

  if (num_count < 2 || bs.color.is_transparent()) return std::nullopt;
  bs.offset_x = nums[0];
  bs.offset_y = nums[1];
  bs.blur_radius = (num_count >= 3) ? nums[2] : 0.0f;
  bs.spread_radius = (num_count >= 4) ? nums[3] : 0.0f;
  return bs;
}

void try_extract_anim(JSContext* ctx,
                      JSValueConst val,
                      AnimProp prop,
                      const AtomTable& atoms,
                      std::vector<DecodedAnimBinding>* out_anim) {
  if (!out_anim || !JS_IsObject(val) || JS_IsNull(val)) return;
  JSValue id_val = JS_GetProperty(ctx, val, atoms.anim_id);
  if (JS_IsNumber(id_val)) {
    uint32_t aid = 0;
    JS_ToUint32(ctx, &aid, id_val);
    std::optional<InterpolateRange> range;
    JSValue rng = JS_GetProperty(ctx, val, atoms.anim_range);
    if (JS_IsArray(rng)) {
      InterpolateRange r;
      JSValue v0 = JS_GetPropertyUint32(ctx, rng, 0);
      JSValue v1 = JS_GetPropertyUint32(ctx, rng, 1);
      JSValue v2 = JS_GetPropertyUint32(ctx, rng, 2);
      JSValue v3 = JS_GetPropertyUint32(ctx, rng, 3);
      JSValue v4 = JS_GetPropertyUint32(ctx, rng, 4);
      JS_ToFloat64(ctx, &r.in_min, v0);
      JS_ToFloat64(ctx, &r.in_max, v1);
      JS_ToFloat64(ctx, &r.out_min, v2);
      JS_ToFloat64(ctx, &r.out_max, v3);
      r.clamp = JS_IsUndefined(v4) ? true : (JS_ToBool(ctx, v4) > 0);
      JS_FreeValue(ctx, v0);
      JS_FreeValue(ctx, v1);
      JS_FreeValue(ctx, v2);
      JS_FreeValue(ctx, v3);
      JS_FreeValue(ctx, v4);
      range = r;
    }
    JS_FreeValue(ctx, rng);
    out_anim->push_back(DecodedAnimBinding{aid, prop, range});
  }
  JS_FreeValue(ctx, id_val);
}

std::optional<float> parse_duration_ms_str(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  if (sv.empty()) return std::nullopt;
  float mult = 1.0f;
  if (sv.ends_with("ms")) {
    sv.remove_suffix(2);
    mult = 1.0f;
  } else if (sv.ends_with("s")) {
    sv.remove_suffix(1);
    mult = 1000.0f;
  }
  float v = 0.0f;
  auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || !std::isfinite(v)) return std::nullopt;
  return std::max(0.0f, v * mult);
}

std::optional<EasingKind> parse_easing_str(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  if (sv == "linear") return EasingKind::Linear;
  if (sv == "ease-in" || sv == "easeIn") return EasingKind::EaseIn;
  if (sv == "ease-out" || sv == "easeOut" || sv == "ease") return EasingKind::EaseOut;
  if (sv == "ease-in-out" || sv == "easeInOut") return EasingKind::EaseInOut;
  return std::nullopt;
}

uint32_t parse_transition_props_str(std::string_view sv) noexcept {
  uint32_t mask = kTransNone;
  size_t i = 0;
  while (i < sv.size()) {
    while (i < sv.size() &&
           (sv[i] == ',' || std::isspace(static_cast<unsigned char>(sv[i])))) {
      ++i;
    }
    size_t start = i;
    while (i < sv.size() && sv[i] != ',' &&
           !std::isspace(static_cast<unsigned char>(sv[i]))) {
      ++i;
    }
    if (i <= start) break;
    std::string_view tok = sv.substr(start, i - start);
    if (tok == "none") return kTransNone;
    if (tok == "all") mask |= kTransAll;
    else if (tok == "colors") mask |= kTransColors;
    else if (tok == "backgroundColor" || tok == "background-color" || tok == "background") {
      mask |= kTransBackgroundColor;
    } else if (tok == "borderColor" || tok == "border-color") {
      mask |= kTransBorderColor;
    } else if (tok == "borderRadius" || tok == "border-radius") {
      mask |= kTransBorderRadius;
    } else if (tok == "opacity") {
      mask |= kTransOpacity;
    } else if (tok == "outlineColor" || tok == "outline-color") {
      mask |= kTransOutlineColor;
    } else if (tok == "outlineWidth" || tok == "outline-width" || tok == "outlineOffset" ||
               tok == "outline-offset") {
      mask |= kTransOutlineWidth;
    } else if (tok == "outline") {
      mask |= (kTransOutlineColor | kTransOutlineWidth);
    } else if (tok == "boxShadow" || tok == "box-shadow") {
      mask |= kTransBoxShadow;
    }
  }
  return mask;
}

std::optional<StyleTransition> parse_transition_shorthand(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  if (sv.empty()) return std::nullopt;
  if (sv == "none") return StyleTransition{kTransNone, 0.0f, 0.0f, EasingKind::EaseOut};

  StyleTransition out;
  out.props = kTransNone;
  bool seen_duration = false;
  bool seen_prop = false;

  // Support comma-separated clauses (union props, take max duration).
  size_t pos = 0;
  while (pos < sv.size()) {
    size_t comma = sv.find(',', pos);
    std::string_view clause =
        (comma == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, comma - pos);
    pos = (comma == std::string_view::npos) ? sv.size() : (comma + 1);

    uint32_t clause_props = kTransNone;
    bool clause_has_dur = false;
    size_t i = 0;
    while (i < clause.size()) {
      while (i < clause.size() && std::isspace(static_cast<unsigned char>(clause[i]))) ++i;
      size_t start = i;
      while (i < clause.size() && !std::isspace(static_cast<unsigned char>(clause[i]))) ++i;
      if (i <= start) break;
      std::string_view tok = clause.substr(start, i - start);
      if (auto ms = parse_duration_ms_str(tok); ms.has_value()) {
        if (!clause_has_dur) {
          out.duration_ms = std::max(out.duration_ms, *ms);
          clause_has_dur = true;
          seen_duration = true;
        } else {
          out.delay_ms = *ms;
        }
      } else if (auto ease = parse_easing_str(tok); ease.has_value()) {
        out.easing = *ease;
      } else if (uint32_t p = parse_transition_props_str(tok); p != kTransNone) {
        clause_props |= p;
        seen_prop = true;
      }
    }
    if (clause_props != kTransNone) {
      out.props |= clause_props;
    } else if (clause_has_dur && !seen_prop) {
      out.props |= kTransAll;
    }
  }
  if (!seen_duration && !seen_prop) return std::nullopt;
  if (out.props == kTransNone && seen_duration) out.props = kTransAll;
  return out;
}

void decode_single_style_obj(JSContext* ctx,
                             JSValueConst obj,
                             const AtomTable& atoms,
                             Style& s,
                             std::vector<DecodedAnimBinding>* out_anim) {
  JSPropertyEnum* props = nullptr;
  uint32_t count = 0;
  if (JS_GetOwnPropertyNames(ctx, &props, &count, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) !=
      0) {
    return;
  }

  // Track edge/corner shorthands so specificity (all -> horiz/vert -> side/corner) matches CSS
  // regardless of JS property iteration order.
  std::optional<float> pad_all, pad_h, pad_v, pad_t, pad_r, pad_b, pad_l;
  std::optional<float> mar_all, mar_h, mar_v, mar_t, mar_r, mar_b, mar_l;
  std::optional<float> bw_all, bw_t, bw_r, bw_b, bw_l;
  std::optional<Color> bc_all, bc_t, bc_r, bc_b, bc_l;
  std::optional<float> br_all, br_tl, br_tr, br_br, br_bl;
  std::optional<StyleTransition> tr_short;
  std::optional<uint32_t> tr_props;
  std::optional<float> tr_dur;
  std::optional<float> tr_delay;
  std::optional<EasingKind> tr_timing;

  for (uint32_t i = 0; i < count; ++i) {
    JSAtom atom = props[i].atom;
    StyleKey k = atoms.lookup_style(atom);
    if (k == StyleKey::Unknown) {
      JS_FreeAtom(ctx, atom);
      continue;
    }

    JSValue v = JS_GetProperty(ctx, obj, atom);
    JS_FreeAtom(ctx, atom);
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
      JS_FreeValue(ctx, v);
      continue;
    }

    float f = 0.0f;
    switch (k) {
      case StyleKey::Flex:
        if (read_float(ctx, v, f)) s.flex = f;
        break;
      case StyleKey::FlexGrow:
        if (read_float(ctx, v, f)) s.flex_grow = f;
        break;
      case StyleKey::FlexShrink:
        if (read_float(ctx, v, f)) s.flex_shrink = f;
        break;
      case StyleKey::FlexDirection:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "row") s.flex_direction = FlexDirection::Row;
          else if (sv == "column") s.flex_direction = FlexDirection::Column;
          else if (sv == "row-reverse") s.flex_direction = FlexDirection::RowReverse;
          else if (sv == "column-reverse") s.flex_direction = FlexDirection::ColumnReverse;
          s.explicit_mask |= kExplicitFlexDirection;
        }
        break;
      case StyleKey::JustifyContent:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "flex-start" || sv == "start") s.justify_content = JustifyContent::FlexStart;
          else if (sv == "center") s.justify_content = JustifyContent::Center;
          else if (sv == "flex-end" || sv == "end") s.justify_content = JustifyContent::FlexEnd;
          else if (sv == "space-between") s.justify_content = JustifyContent::SpaceBetween;
          else if (sv == "space-around") s.justify_content = JustifyContent::SpaceAround;
          else if (sv == "space-evenly") s.justify_content = JustifyContent::SpaceEvenly;
          s.explicit_mask |= kExplicitJustifyContent;
        }
        break;
      case StyleKey::AlignItems:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "stretch") s.align_items = AlignItems::Stretch;
          else if (sv == "flex-start" || sv == "start") s.align_items = AlignItems::FlexStart;
          else if (sv == "center") s.align_items = AlignItems::Center;
          else if (sv == "flex-end" || sv == "end") s.align_items = AlignItems::FlexEnd;
          else if (sv == "baseline") s.align_items = AlignItems::Baseline;
          s.explicit_mask |= kExplicitAlignItems;
        }
        break;
      case StyleKey::AlignSelf:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "auto") s.align_self = AlignSelf::Auto;
          else if (sv == "stretch") s.align_self = AlignSelf::Stretch;
          else if (sv == "flex-start" || sv == "start") s.align_self = AlignSelf::FlexStart;
          else if (sv == "center") s.align_self = AlignSelf::Center;
          else if (sv == "flex-end" || sv == "end") s.align_self = AlignSelf::FlexEnd;
          else if (sv == "baseline") s.align_self = AlignSelf::Baseline;
          s.explicit_mask |= kExplicitAlignSelf;
        }
        break;
      case StyleKey::FlexWrap:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "nowrap") s.flex_wrap = FlexWrap::NoWrap;
          else if (sv == "wrap") s.flex_wrap = FlexWrap::Wrap;
          else if (sv == "wrap-reverse") s.flex_wrap = FlexWrap::WrapReverse;
          s.explicit_mask |= kExplicitFlexWrap;
        }
        break;
      case StyleKey::Position:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "absolute") s.position = PositionType::Absolute;
          else if (sv == "relative") s.position = PositionType::Relative;
          s.explicit_mask |= kExplicitPosition;
        }
        break;
      case StyleKey::Top:
        if (auto d = parse_dimension(ctx, v)) s.top = *d;
        break;
      case StyleKey::Right:
        if (auto d = parse_dimension(ctx, v)) s.right = *d;
        break;
      case StyleKey::Bottom:
        if (auto d = parse_dimension(ctx, v)) s.bottom = *d;
        break;
      case StyleKey::Left:
        if (auto d = parse_dimension(ctx, v)) s.left = *d;
        break;
      case StyleKey::ZIndex:
        if (JS_IsNumber(v)) {
          int32_t z = 0;
          if (JS_ToInt32(ctx, &z, v) == 0) {
            s.z_index = z;
            s.explicit_mask |= kExplicitZIndex;
          }
        }
        break;
      case StyleKey::Gap:
        if (read_float(ctx, v, f)) s.gap = f;
        break;
      case StyleKey::RowGap:
        if (read_float(ctx, v, f)) s.row_gap = f;
        break;
      case StyleKey::ColumnGap:
        if (read_float(ctx, v, f)) s.column_gap = f;
        break;
      case StyleKey::Width:
        if (auto d = parse_dimension(ctx, v)) s.width = *d;
        break;
      case StyleKey::Height:
        if (auto d = parse_dimension(ctx, v)) s.height = *d;
        break;
      case StyleKey::MinWidth:
        if (auto d = parse_dimension(ctx, v)) s.min_width = *d;
        break;
      case StyleKey::MaxWidth:
        if (auto d = parse_dimension(ctx, v)) s.max_width = *d;
        break;
      case StyleKey::MinHeight:
        if (auto d = parse_dimension(ctx, v)) s.min_height = *d;
        break;
      case StyleKey::MaxHeight:
        if (auto d = parse_dimension(ctx, v)) s.max_height = *d;
        break;
      case StyleKey::Padding:
        if (read_float(ctx, v, f)) pad_all = f;
        break;
      case StyleKey::PaddingHorizontal:
        if (read_float(ctx, v, f)) pad_h = f;
        break;
      case StyleKey::PaddingVertical:
        if (read_float(ctx, v, f)) pad_v = f;
        break;
      case StyleKey::PaddingTop:
        if (read_float(ctx, v, f)) pad_t = f;
        break;
      case StyleKey::PaddingRight:
        if (read_float(ctx, v, f)) pad_r = f;
        break;
      case StyleKey::PaddingBottom:
        if (read_float(ctx, v, f)) pad_b = f;
        break;
      case StyleKey::PaddingLeft:
        if (read_float(ctx, v, f)) pad_l = f;
        break;
      case StyleKey::Margin:
        if (read_float(ctx, v, f)) mar_all = f;
        break;
      case StyleKey::MarginHorizontal:
        if (read_float(ctx, v, f)) mar_h = f;
        break;
      case StyleKey::MarginVertical:
        if (read_float(ctx, v, f)) mar_v = f;
        break;
      case StyleKey::MarginTop:
        if (read_float(ctx, v, f)) mar_t = f;
        break;
      case StyleKey::MarginRight:
        if (read_float(ctx, v, f)) mar_r = f;
        break;
      case StyleKey::MarginBottom:
        if (read_float(ctx, v, f)) mar_b = f;
        break;
      case StyleKey::MarginLeft:
        if (read_float(ctx, v, f)) mar_l = f;
        break;
      case StyleKey::BackgroundColor:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) {
            s.view.background_color = *c;
            s.inline_background_color = *c;
            s.explicit_mask |= kExplicitBackgroundColor;
          }
        }
        break;
      case StyleKey::BackgroundImage:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "none" || sv.empty()) {
            if (s.view.extra) s.view.ensure_extra().background_gradient.reset();
            s.explicit_mask |= kExplicitBackgroundGradient;
          } else if (auto g = LinearGradient::parse(sv)) {
            s.view.ensure_extra().background_gradient = std::move(*g);
            s.explicit_mask |= kExplicitBackgroundGradient;
          }
        }
        break;
      case StyleKey::BorderRadius:
        if (read_float(ctx, v, f)) { br_all = f; s.explicit_mask |= kExplicitBorderRadii; }
        break;
      case StyleKey::BorderTopLeftRadius:
        if (read_float(ctx, v, f)) { br_tl = f; s.explicit_mask |= kExplicitBorderRadii; }
        break;
      case StyleKey::BorderTopRightRadius:
        if (read_float(ctx, v, f)) { br_tr = f; s.explicit_mask |= kExplicitBorderRadii; }
        break;
      case StyleKey::BorderBottomRightRadius:
        if (read_float(ctx, v, f)) { br_br = f; s.explicit_mask |= kExplicitBorderRadii; }
        break;
      case StyleKey::BorderBottomLeftRadius:
        if (read_float(ctx, v, f)) { br_bl = f; s.explicit_mask |= kExplicitBorderRadii; }
        break;
      case StyleKey::BorderWidth:
        if (read_float(ctx, v, f)) { bw_all = f; s.explicit_mask |= kExplicitBorderWidths; }
        break;
      case StyleKey::BorderTopWidth:
        if (read_float(ctx, v, f)) { bw_t = f; s.explicit_mask |= kExplicitBorderWidths; }
        break;
      case StyleKey::BorderRightWidth:
        if (read_float(ctx, v, f)) { bw_r = f; s.explicit_mask |= kExplicitBorderWidths; }
        break;
      case StyleKey::BorderBottomWidth:
        if (read_float(ctx, v, f)) { bw_b = f; s.explicit_mask |= kExplicitBorderWidths; }
        break;
      case StyleKey::BorderLeftWidth:
        if (read_float(ctx, v, f)) { bw_l = f; s.explicit_mask |= kExplicitBorderWidths; }
        break;
      case StyleKey::BorderColor:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) { bc_all = *c; s.explicit_mask |= kExplicitBorderColors; }
        }
        break;
      case StyleKey::BorderTopColor:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) { bc_t = *c; s.explicit_mask |= kExplicitBorderColors; }
        }
        break;
      case StyleKey::BorderRightColor:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) { bc_r = *c; s.explicit_mask |= kExplicitBorderColors; }
        }
        break;
      case StyleKey::BorderBottomColor:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) { bc_b = *c; s.explicit_mask |= kExplicitBorderColors; }
        }
        break;
      case StyleKey::BorderLeftColor:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) { bc_l = *c; s.explicit_mask |= kExplicitBorderColors; }
        }
        break;
      case StyleKey::OutlineWidth:
        if (read_float(ctx, v, f)) {
          s.view.ensure_extra().outline.width = std::max(0.0f, f);
          s.explicit_mask |= kExplicitOutlineWidth;
        }
        break;
      case StyleKey::OutlineColor:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) {
            s.view.ensure_extra().outline.color = *c;
            s.explicit_mask |= kExplicitOutlineColor;
          }
        }
        break;
      case StyleKey::OutlineOffset:
        if (read_float(ctx, v, f)) {
          s.view.ensure_extra().outline.offset = f;
          s.explicit_mask |= kExplicitOutlineOffset;
        }
        break;
      case StyleKey::Opacity:
        if (read_float(ctx, v, f)) {
          s.view.opacity = f;
          s.explicit_mask |= kExplicitOpacity;
        } else if (JS_IsObject(v)) {
          try_extract_anim(ctx, v, AnimProp::Opacity, atoms, out_anim);
        }
        break;
      case StyleKey::Overflow:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "hidden") s.view.overflow = Overflow::Hidden;
          else if (sv == "visible") s.view.overflow = Overflow::Visible;
          s.explicit_mask |= kExplicitOverflow;
        }
        break;
      case StyleKey::BoxShadow:
        if (ScopedJsStr str(ctx, v); str) {
          s.view.box_shadow = parse_box_shadow_string(str.view());
          s.explicit_mask |= kExplicitBoxShadow;
        } else if (JS_IsObject(v)) {
          BoxShadow bs;
          JSValue ox = JS_GetProperty(ctx, v, atoms.offsetX);
          JSValue oy = JS_GetProperty(ctx, v, atoms.offsetY);
          JSValue br = JS_GetProperty(ctx, v, atoms.blurRadius);
          JSValue sr = JS_GetProperty(ctx, v, atoms.spreadRadius);
          JSValue col = JS_GetProperty(ctx, v, atoms.color);
          JSValue ins = JS_GetProperty(ctx, v, atoms.inset);
          read_float(ctx, ox, bs.offset_x);
          read_float(ctx, oy, bs.offset_y);
          read_float(ctx, br, bs.blur_radius);
          read_float(ctx, sr, bs.spread_radius);
          if (ScopedJsStr cstr(ctx, col); cstr) {
            if (auto c = Color::parse(cstr.view())) bs.color = *c;
          }
          if (!JS_IsUndefined(ins)) bs.inset = JS_ToBool(ctx, ins) > 0;
          JS_FreeValue(ctx, ox);
          JS_FreeValue(ctx, oy);
          JS_FreeValue(ctx, br);
          JS_FreeValue(ctx, sr);
          JS_FreeValue(ctx, col);
          JS_FreeValue(ctx, ins);
          if (!bs.color.is_transparent()) s.view.box_shadow = bs;
          s.explicit_mask |= kExplicitBoxShadow;
        }
        break;
      case StyleKey::Transition:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto t = parse_transition_shorthand(str.view())) {
            tr_short = *t;
          }
        }
        break;
      case StyleKey::TransitionProperty:
        if (ScopedJsStr str(ctx, v); str) {
          tr_props = parse_transition_props_str(str.view());
        }
        break;
      case StyleKey::TransitionDuration:
        if (read_float(ctx, v, f)) {
          tr_dur = std::max(0.0f, f);
        } else if (ScopedJsStr str(ctx, v); str) {
          if (auto ms = parse_duration_ms_str(str.view())) tr_dur = *ms;
        }
        break;
      case StyleKey::TransitionDelay:
        if (read_float(ctx, v, f)) {
          tr_delay = std::max(0.0f, f);
        } else if (ScopedJsStr str(ctx, v); str) {
          if (auto ms = parse_duration_ms_str(str.view())) tr_delay = *ms;
        }
        break;
      case StyleKey::TransitionTimingFunction:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto e = parse_easing_str(str.view())) tr_timing = *e;
        }
        break;
      case StyleKey::Focusable:
        s.view.focusable = JS_ToBool(ctx, v) > 0;
        s.explicit_mask |= kExplicitFocusable;
        break;
      case StyleKey::PointerEvents:
        if (ScopedJsStr str(ctx, v); str) {
          s.view.pointer_events_none = (str.view() == "none");
          s.explicit_mask |= kExplicitPointerEvents;
        }
        break;
      case StyleKey::Cursor:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "auto") s.view.cursor = Cursor::Auto;
          else if (sv == "default") s.view.cursor = Cursor::Default;
          else if (sv == "pointer") s.view.cursor = Cursor::Pointer;
          else if (sv == "text") s.view.cursor = Cursor::Text;
          else if (sv == "col-resize") s.view.cursor = Cursor::ColResize;
          else if (sv == "row-resize") s.view.cursor = Cursor::RowResize;
          else if (sv == "grab") s.view.cursor = Cursor::Grab;
          else if (sv == "grabbing") s.view.cursor = Cursor::Grabbing;
          else if (sv == "not-allowed") s.view.cursor = Cursor::NotAllowed;
          s.explicit_mask |= kExplicitCursor;
        }
        break;
      case StyleKey::Transform:
        if (out_anim && JS_IsObject(v)) {
          auto check = [&](JSAtom a, AnimProp p) {
            JSValue tv = JS_GetProperty(ctx, v, a);
            if (JS_IsObject(tv)) try_extract_anim(ctx, tv, p, atoms, out_anim);
            JS_FreeValue(ctx, tv);
          };
          check(atoms.translateX, AnimProp::TranslateX);
          check(atoms.translateY, AnimProp::TranslateY);
          check(atoms.scale, AnimProp::Scale);
          check(atoms.rotate, AnimProp::Rotation);
        }
        break;
      case StyleKey::Color:
        if (ScopedJsStr str(ctx, v); str) {
          if (auto c = Color::parse(str.view())) s.color = *c;
        }
        break;
      case StyleKey::FontSize:
        if (read_float(ctx, v, f)) s.font_size = f;
        break;
      case StyleKey::LineHeight:
        if (read_float(ctx, v, f)) s.line_height = f;
        break;
      case StyleKey::FontWeight:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "bold" || sv == "700") s.font_weight = FontWeight::Bold;
          else if (sv == "600" || sv == "semibold") s.font_weight = FontWeight::SemiBold;
          else if (sv == "500" || sv == "medium") s.font_weight = FontWeight::Medium;
          else if (sv == "normal" || sv == "400") s.font_weight = FontWeight::Normal;
        } else if (read_float(ctx, v, f)) {
          if (f >= 700.0f) s.font_weight = FontWeight::Bold;
          else if (f >= 600.0f) s.font_weight = FontWeight::SemiBold;
          else if (f >= 500.0f) s.font_weight = FontWeight::Medium;
          else s.font_weight = FontWeight::Normal;
        }
        break;
      case StyleKey::FontStyle:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "italic") s.font_style = FontStyle::Italic;
          else if (sv == "normal") s.font_style = FontStyle::Normal;
        }
        break;
      case StyleKey::FontVariant:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "tabular-nums") s.font_variant = FontVariant::TabularNums;
          else if (sv == "normal") s.font_variant = FontVariant::Normal;
        } else if (JS_IsArray(v)) {
          JSValue lv = JS_GetProperty(ctx, v, atoms.length);
          uint32_t len = 0;
          JS_ToUint32(ctx, &len, lv);
          JS_FreeValue(ctx, lv);
          FontVariant fv = FontVariant::Normal;
          for (uint32_t j = 0; j < len; ++j) {
            JSValue item = JS_GetPropertyUint32(ctx, v, j);
            if (ScopedJsStr s2(ctx, item); s2 && s2.view() == "tabular-nums") {
              fv = FontVariant::TabularNums;
            }
            JS_FreeValue(ctx, item);
          }
          s.font_variant = fv;
        }
        break;
      case StyleKey::TextDecorationLine:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "underline") s.text_decoration_line = TextDecorationLine::Underline;
          else if (sv == "line-through") s.text_decoration_line = TextDecorationLine::LineThrough;
          else if (sv == "underline line-through" || sv == "line-through underline") {
            s.text_decoration_line = TextDecorationLine::UnderlineLineThrough;
          } else if (sv == "none") {
            s.text_decoration_line = TextDecorationLine::None;
          }
          s.explicit_mask |= kExplicitTextDecorationLine;
        }
        break;
      case StyleKey::LetterSpacing:
        if (read_float(ctx, v, f)) s.letter_spacing = f;
        break;
      case StyleKey::TextAlign:
        if (ScopedJsStr str(ctx, v); str) {
          auto sv = str.view();
          if (sv == "center") s.text_align = TextAlign::Center;
          else if (sv == "right") s.text_align = TextAlign::Right;
          else if (sv == "left") s.text_align = TextAlign::Left;
        }
        break;
      case StyleKey::FontFamily:
        if (ScopedJsStr str(ctx, v); str) {
          s.font_family = std::string(str.view());
        }
        break;
      case StyleKey::Unknown:
        break;
    }

    JS_FreeValue(ctx, v);
  }
  js_free(ctx, props);

  // Resolve edge specificity cleanly
  if (pad_all) s.padding.top = s.padding.right = s.padding.bottom = s.padding.left = *pad_all;
  if (pad_h) s.padding.left = s.padding.right = *pad_h;
  if (pad_v) s.padding.top = s.padding.bottom = *pad_v;
  if (pad_t) s.padding.top = *pad_t;
  if (pad_r) s.padding.right = *pad_r;
  if (pad_b) s.padding.bottom = *pad_b;
  if (pad_l) s.padding.left = *pad_l;

  if (mar_all) s.margin.top = s.margin.right = s.margin.bottom = s.margin.left = *mar_all;
  if (mar_h) s.margin.left = s.margin.right = *mar_h;
  if (mar_v) s.margin.top = s.margin.bottom = *mar_v;
  if (mar_t) s.margin.top = *mar_t;
  if (mar_r) s.margin.right = *mar_r;
  if (mar_b) s.margin.bottom = *mar_b;
  if (mar_l) s.margin.left = *mar_l;

  if (bw_all) s.view.border_widths = BorderWidths::all(*bw_all);
  if (bw_t) s.view.border_widths.top = *bw_t;
  if (bw_r) s.view.border_widths.right = *bw_r;
  if (bw_b) s.view.border_widths.bottom = *bw_b;
  if (bw_l) s.view.border_widths.left = *bw_l;

  if (bc_all) s.view.border_colors = BorderColors::all(*bc_all);
  if (bc_t) s.view.border_colors.top = *bc_t;
  if (bc_r) s.view.border_colors.right = *bc_r;
  if (bc_b) s.view.border_colors.bottom = *bc_b;
  if (bc_l) s.view.border_colors.left = *bc_l;

  if (br_all) s.view.border_radii = BorderRadii::all(*br_all);
  if (br_tl) s.view.border_radii.top_left = *br_tl;
  if (br_tr) s.view.border_radii.top_right = *br_tr;
  if (br_br) s.view.border_radii.bottom_right = *br_br;
  if (br_bl) s.view.border_radii.bottom_left = *br_bl;

  if (tr_short || tr_props || tr_dur || tr_delay || tr_timing) {
    auto& tr = s.view.ensure_extra().transition;
    if (tr_short) {
      tr = *tr_short;
      s.explicit_mask |= (kExplicitTransitionProps | kExplicitTransitionDuration |
                          kExplicitTransitionDelay | kExplicitTransitionTiming);
    }
    if (tr_props) {
      tr.props = *tr_props;
      s.explicit_mask |= kExplicitTransitionProps;
    }
    if (tr_dur) {
      tr.duration_ms = *tr_dur;
      s.explicit_mask |= kExplicitTransitionDuration;
      if (!tr_short && !tr_props && tr.props == kTransNone && *tr_dur > 0.0f) {
        tr.props = kTransAll;
        s.explicit_mask |= kExplicitTransitionProps;
      }
    }
    if (tr_delay) {
      tr.delay_ms = *tr_delay;
      s.explicit_mask |= kExplicitTransitionDelay;
    }
    if (tr_timing) {
      tr.easing = *tr_timing;
      s.explicit_mask |= kExplicitTransitionTiming;
    }
  }
}

void decode_style_recursive(JSContext* ctx,
                            JSValueConst val,
                            const AtomTable& atoms,
                            Style& s,
                            std::vector<DecodedAnimBinding>* out_anim,
                            int depth) {
  if (depth > 8 || JS_IsNull(val) || JS_IsUndefined(val) || JS_IsBool(val)) return;
  if (JS_IsArray(val)) {
    JSValue lv = JS_GetProperty(ctx, val, atoms.length);
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    for (uint32_t i = 0; i < len; ++i) {
      JSValue item = JS_GetPropertyUint32(ctx, val, i);
      decode_style_recursive(ctx, item, atoms, s, out_anim, depth + 1);
      JS_FreeValue(ctx, item);
    }
    return;
  }
  if (JS_IsObject(val)) {
    decode_single_style_obj(ctx, val, atoms, s, out_anim);
  }
}

}  // namespace

Style decode_style_value(JSContext* ctx,
                         JSValueConst val,
                         const AtomTable& atoms,
                         std::vector<DecodedAnimBinding>* out_anim) {
  Style s;
  decode_style_recursive(ctx, val, atoms, s, out_anim, 0);
  return s;
}

NativeValue js_to_native_value(JSContext* ctx, JSValueConst val, int depth) {
  if (depth > 16 || JS_IsNull(val) || JS_IsUndefined(val)) {
    return NativeValue(nullptr);
  }
  if (JS_IsBool(val)) {
    return NativeValue(JS_ToBool(ctx, val) > 0);
  }
  if (JS_IsNumber(val)) {
    double d = 0.0;
    JS_ToFloat64(ctx, &d, val);
    return NativeValue(d);
  }
  if (JS_IsString(val)) {
    ScopedJsStr s(ctx, val);
    return NativeValue(s ? std::string(s.view()) : std::string{});
  }
  if (JS_IsArray(val)) {
    NativeValue::Array arr;
    JSValue lv = JS_GetPropertyStr(ctx, val, "length");
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    arr.reserve(len);
    for (uint32_t i = 0; i < len; ++i) {
      JSValue item = JS_GetPropertyUint32(ctx, val, i);
      arr.push_back(js_to_native_value(ctx, item, depth + 1));
      JS_FreeValue(ctx, item);
    }
    return NativeValue(std::move(arr));
  }
  if (JS_IsObject(val)) {
    NativeValue::Object obj;
    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(
            ctx, &props, &count, val, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
      for (uint32_t i = 0; i < count; ++i) {
        const char* k = JS_AtomToCString(ctx, props[i].atom);
        std::string key = k ? k : "";
        JS_FreeCString(ctx, k);
        JSValue prop_val = JS_GetProperty(ctx, val, props[i].atom);
        obj.emplace(std::move(key), js_to_native_value(ctx, prop_val, depth + 1));
        JS_FreeValue(ctx, prop_val);
        JS_FreeAtom(ctx, props[i].atom);
      }
      js_free(ctx, props);
    }
    return NativeValue(std::move(obj));
  }
  return NativeValue(nullptr);
}

JSValue native_value_to_js(JSContext* ctx, const NativeValue& val) {
  if (val.is_null()) return JS_NULL;
  if (val.is_bool()) return JS_NewBool(ctx, val.as_bool() ? 1 : 0);
  if (val.is_number()) return JS_NewFloat64(ctx, val.as_number());
  if (val.is_string()) {
    const auto& s = val.as_string();
    return JS_NewStringLen(ctx, s.data(), s.size());
  }
  if (val.is_array()) {
    const auto& arr = val.as_array();
    JSValue out = JS_NewArray(ctx);
    for (uint32_t i = 0; i < arr.size(); ++i) {
      JS_SetPropertyUint32(ctx, out, i, native_value_to_js(ctx, arr[i]));
    }
    return out;
  }
  if (val.is_object()) {
    const auto& obj = val.as_object();
    JSValue out = JS_NewObject(ctx);
    for (const auto& [k, v] : obj) {
      JS_SetPropertyStr(ctx, out, k.c_str(), native_value_to_js(ctx, v));
    }
    return out;
  }
  return JS_UNDEFINED;
}

JsBufferView extract_js_buffer_view(JSContext* ctx, JSValueConst val) {
  JsBufferView out;
  out.ctx = ctx;

  if (JS_IsArrayBuffer(val)) {
    size_t sz = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &sz, val);
    if (!p && sz == 0) {
      JSValue exc = JS_GetException(ctx);
      if (!JS_IsNull(exc) && !JS_IsUndefined(exc)) {
        JS_Throw(ctx, exc);
        out.status = JsBufferResult::Exception;
        return out;
      }
      JS_FreeValue(ctx, exc);
    }
    out.data = p;
    out.length = sz;
    out.status = JsBufferResult::Ok;
    return out;
  }

  if (JS_GetTypedArrayType(val) >= 0) {
    size_t byte_offset = 0;
    size_t byte_length = 0;
    size_t bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &byte_offset, &byte_length, &bpe);
    if (JS_IsException(ab)) {
      out.status = JsBufferResult::Exception;
      return out;
    }
    size_t ab_size = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &ab_size, ab);
    if ((!p && byte_length > 0) || byte_offset + byte_length > ab_size) {
      JS_FreeValue(ctx, ab);
      JS_ThrowTypeError(ctx, "detached or invalid ArrayBufferView");
      out.status = JsBufferResult::Exception;
      return out;
    }
    out.owner_ab = ab;
    out.data = p ? (p + byte_offset) : nullptr;
    out.length = byte_length;
    out.status = JsBufferResult::Ok;
    return out;
  }

  if (JS_IsDataView(val)) {
    JSValue ab = JS_GetPropertyStr(ctx, val, "buffer");
    if (JS_IsException(ab)) {
      out.status = JsBufferResult::Exception;
      return out;
    }
    JSValue off_v = JS_GetPropertyStr(ctx, val, "byteOffset");
    JSValue len_v = JS_GetPropertyStr(ctx, val, "byteLength");
    int64_t offset = 0;
    int64_t byte_length = 0;
    bool err = JS_IsException(off_v) || JS_IsException(len_v) ||
               JS_ToInt64(ctx, &offset, off_v) < 0 || JS_ToInt64(ctx, &byte_length, len_v) < 0;
    JS_FreeValue(ctx, off_v);
    JS_FreeValue(ctx, len_v);
    if (err || offset < 0 || byte_length < 0) {
      JS_FreeValue(ctx, ab);
      out.status = JsBufferResult::Exception;
      return out;
    }
    size_t ab_size = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &ab_size, ab);
    if ((!p && byte_length > 0) ||
        static_cast<size_t>(offset) + static_cast<size_t>(byte_length) > ab_size) {
      JS_FreeValue(ctx, ab);
      JS_ThrowTypeError(ctx, "detached or invalid DataView");
      out.status = JsBufferResult::Exception;
      return out;
    }
    out.owner_ab = ab;
    out.data = p ? (p + static_cast<size_t>(offset)) : nullptr;
    out.length = static_cast<size_t>(byte_length);
    out.status = JsBufferResult::Ok;
    return out;
  }

  out.status = JsBufferResult::NotBuffer;
  return out;
}

bool copy_js_buffer_bytes(JSContext* ctx, JSValueConst val, std::vector<uint8_t>& out) {
  JsBufferView view = extract_js_buffer_view(ctx, val);
  if (view.status == JsBufferResult::Exception) {
    JS_FreeValue(ctx, JS_GetException(ctx));
    return false;
  }
  if (!view.ok()) return false;
  if (view.length > 0 && view.data) {
    out.assign(view.data, view.data + view.length);
  } else {
    out.clear();
  }
  return true;
}

}  // namespace cppsh::detail
