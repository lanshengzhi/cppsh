#include "protocol.hpp"

#include <charconv>
#include <cstring>
#include <string>
#include <string_view>

namespace cppsh::detail {

namespace {

std::optional<double> read_number(JSContext* ctx, JSValueConst val) {
  if (JS_IsNumber(val)) {
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, val) == 0) {
      return d;
    }
  }
  return std::nullopt;
}

std::optional<std::string> read_string(JSContext* ctx, JSValueConst val) {
  if (!JS_IsString(val)) return std::nullopt;
  size_t len = 0;
  const char* s = JS_ToCStringLen(ctx, &len, val);
  if (!s) return std::nullopt;
  std::string out(s, len);
  JS_FreeCString(ctx, s);
  return out;
}

std::optional<Dimension> read_dimension(JSContext* ctx, JSValueConst val) {
  if (auto n = read_number(ctx, val)) {
    return Dimension::points(static_cast<float>(*n));
  }
  if (auto s = read_string(ctx, val)) {
    std::string_view sv = *s;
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
  }
  return std::nullopt;
}

void read_color_prop(JSContext* ctx, JSValueConst obj, const char* name, std::optional<Color>& out) {
  JSValue v = JS_GetPropertyStr(ctx, obj, name);
  if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
    if (auto s = read_string(ctx, v)) {
      if (auto c = Color::parse(*s)) {
        out = *c;
      }
    }
  }
  JS_FreeValue(ctx, v);
}

void read_color_prop(JSContext* ctx, JSValueConst obj, const char* name, Color& out) {
  std::optional<Color> tmp;
  read_color_prop(ctx, obj, name, tmp);
  if (tmp.has_value()) out = *tmp;
}

void read_float_prop(JSContext* ctx, JSValueConst obj, const char* name, std::optional<float>& out) {
  JSValue v = JS_GetPropertyStr(ctx, obj, name);
  if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
    if (auto n = read_number(ctx, v)) {
      out = static_cast<float>(*n);
    }
  }
  JS_FreeValue(ctx, v);
}

void read_float_prop(JSContext* ctx, JSValueConst obj, const char* name, float& out) {
  std::optional<float> tmp;
  read_float_prop(ctx, obj, name, tmp);
  if (tmp.has_value()) out = *tmp;
}

void read_edges_props(JSContext* ctx,
                      JSValueConst obj,
                      const char* all,
                      const char* horiz,
                      const char* vert,
                      const char* top,
                      const char* right,
                      const char* bottom,
                      const char* left,
                      Edges& out) {
  std::optional<float> v;
  read_float_prop(ctx, obj, all, v);
  if (v.has_value()) {
    out.top = out.right = out.bottom = out.left = *v;
  }
  v.reset();
  read_float_prop(ctx, obj, horiz, v);
  if (v.has_value()) {
    out.left = out.right = *v;
  }
  v.reset();
  read_float_prop(ctx, obj, vert, v);
  if (v.has_value()) {
    out.top = out.bottom = *v;
  }
  read_float_prop(ctx, obj, top, out.top);
  read_float_prop(ctx, obj, right, out.right);
  read_float_prop(ctx, obj, bottom, out.bottom);
  read_float_prop(ctx, obj, left, out.left);
}

void read_dim_prop(JSContext* ctx, JSValueConst obj, const char* name, Dimension& out) {
  JSValue v = JS_GetPropertyStr(ctx, obj, name);
  if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
    if (auto d = read_dimension(ctx, v)) {
      out = *d;
    }
  }
  JS_FreeValue(ctx, v);
}

}  // namespace

Style decode_style_object(JSContext* ctx, JSValueConst obj) {
  Style s;
  if (!JS_IsObject(obj) || JS_IsNull(obj)) {
    return s;
  }

  // Layout
  read_float_prop(ctx, obj, "flex", s.flex);
  read_float_prop(ctx, obj, "flexGrow", s.flex_grow);
  read_float_prop(ctx, obj, "flexShrink", s.flex_shrink);

  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "flexDirection");
    if (auto str = read_string(ctx, v)) {
      if (*str == "row") s.flex_direction = FlexDirection::Row;
      else if (*str == "column") s.flex_direction = FlexDirection::Column;
      else if (*str == "row-reverse") s.flex_direction = FlexDirection::RowReverse;
      else if (*str == "column-reverse") s.flex_direction = FlexDirection::ColumnReverse;
    }
    JS_FreeValue(ctx, v);
  }
  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "justifyContent");
    if (auto str = read_string(ctx, v)) {
      if (*str == "flex-start" || *str == "start") s.justify_content = JustifyContent::FlexStart;
      else if (*str == "center") s.justify_content = JustifyContent::Center;
      else if (*str == "flex-end" || *str == "end") s.justify_content = JustifyContent::FlexEnd;
      else if (*str == "space-between") s.justify_content = JustifyContent::SpaceBetween;
      else if (*str == "space-around") s.justify_content = JustifyContent::SpaceAround;
      else if (*str == "space-evenly") s.justify_content = JustifyContent::SpaceEvenly;
    }
    JS_FreeValue(ctx, v);
  }
  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "alignItems");
    if (auto str = read_string(ctx, v)) {
      if (*str == "stretch") s.align_items = AlignItems::Stretch;
      else if (*str == "flex-start" || *str == "start") s.align_items = AlignItems::FlexStart;
      else if (*str == "center") s.align_items = AlignItems::Center;
      else if (*str == "flex-end" || *str == "end") s.align_items = AlignItems::FlexEnd;
      else if (*str == "baseline") s.align_items = AlignItems::Baseline;
    }
    JS_FreeValue(ctx, v);
  }
  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "alignSelf");
    if (auto str = read_string(ctx, v)) {
      if (*str == "auto") s.align_self = AlignSelf::Auto;
      else if (*str == "stretch") s.align_self = AlignSelf::Stretch;
      else if (*str == "flex-start" || *str == "start") s.align_self = AlignSelf::FlexStart;
      else if (*str == "center") s.align_self = AlignSelf::Center;
      else if (*str == "flex-end" || *str == "end") s.align_self = AlignSelf::FlexEnd;
      else if (*str == "baseline") s.align_self = AlignSelf::Baseline;
    }
    JS_FreeValue(ctx, v);
  }
  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "flexWrap");
    if (auto str = read_string(ctx, v)) {
      if (*str == "nowrap") s.flex_wrap = FlexWrap::NoWrap;
      else if (*str == "wrap") s.flex_wrap = FlexWrap::Wrap;
      else if (*str == "wrap-reverse") s.flex_wrap = FlexWrap::WrapReverse;
    }
    JS_FreeValue(ctx, v);
  }

  read_float_prop(ctx, obj, "gap", s.gap);
  read_float_prop(ctx, obj, "rowGap", s.row_gap);
  read_float_prop(ctx, obj, "columnGap", s.column_gap);

  read_dim_prop(ctx, obj, "width", s.width);
  read_dim_prop(ctx, obj, "height", s.height);
  read_dim_prop(ctx, obj, "minWidth", s.min_width);
  read_dim_prop(ctx, obj, "maxWidth", s.max_width);
  read_dim_prop(ctx, obj, "minHeight", s.min_height);
  read_dim_prop(ctx, obj, "maxHeight", s.max_height);

  read_edges_props(ctx,
                   obj,
                   "padding",
                   "paddingHorizontal",
                   "paddingVertical",
                   "paddingTop",
                   "paddingRight",
                   "paddingBottom",
                   "paddingLeft",
                   s.padding);

  read_edges_props(ctx,
                   obj,
                   "margin",
                   "marginHorizontal",
                   "marginVertical",
                   "marginTop",
                   "marginRight",
                   "marginBottom",
                   "marginLeft",
                   s.margin);

  // Visual
  read_color_prop(ctx, obj, "backgroundColor", s.view.background_color);
  read_float_prop(ctx, obj, "borderRadius", s.view.border_radius);
  read_float_prop(ctx, obj, "borderWidth", s.view.border_width);
  read_color_prop(ctx, obj, "borderColor", s.view.border_color);
  read_float_prop(ctx, obj, "opacity", s.view.opacity);

  // Text
  read_color_prop(ctx, obj, "color", s.color);
  read_float_prop(ctx, obj, "fontSize", s.font_size);
  read_float_prop(ctx, obj, "lineHeight", s.line_height);
  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "fontWeight");
    if (auto str = read_string(ctx, v)) {
      if (*str == "bold" || *str == "700") s.font_weight = FontWeight::Bold;
      else if (*str == "600" || *str == "semibold") s.font_weight = FontWeight::SemiBold;
      else if (*str == "500" || *str == "medium") s.font_weight = FontWeight::Medium;
      else if (*str == "normal" || *str == "400") s.font_weight = FontWeight::Normal;
    } else if (auto n = read_number(ctx, v)) {
      if (*n >= 700.0) s.font_weight = FontWeight::Bold;
      else if (*n >= 600.0) s.font_weight = FontWeight::SemiBold;
      else if (*n >= 500.0) s.font_weight = FontWeight::Medium;
      else s.font_weight = FontWeight::Normal;
    }
    JS_FreeValue(ctx, v);
  }
  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "textAlign");
    if (auto str = read_string(ctx, v)) {
      if (*str == "center") s.text_align = TextAlign::Center;
      else if (*str == "right") s.text_align = TextAlign::Right;
      else if (*str == "left") s.text_align = TextAlign::Left;
    }
    JS_FreeValue(ctx, v);
  }
  {
    JSValue v = JS_GetPropertyStr(ctx, obj, "fontFamily");
    if (auto str = read_string(ctx, v)) {
      s.font_family = std::move(*str);
    }
    JS_FreeValue(ctx, v);
  }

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
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, val);
    if (!s) return NativeValue(std::string{});
    std::string out(s, len);
    JS_FreeCString(ctx, s);
    return NativeValue(std::move(out));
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

}  // namespace cppsh::detail
