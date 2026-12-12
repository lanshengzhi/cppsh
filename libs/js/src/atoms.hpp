#pragma once

#include <quickjs.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace cppsh::detail {

enum class StyleKey : uint8_t {
  Unknown = 0,
  Flex,
  FlexGrow,
  FlexShrink,
  FlexDirection,
  JustifyContent,
  AlignItems,
  AlignSelf,
  FlexWrap,
  Position,
  Top,
  Right,
  Bottom,
  Left,
  ZIndex,
  Gap,
  RowGap,
  ColumnGap,
  Width,
  Height,
  MinWidth,
  MaxWidth,
  MinHeight,
  MaxHeight,
  Padding,
  PaddingHorizontal,
  PaddingVertical,
  PaddingTop,
  PaddingRight,
  PaddingBottom,
  PaddingLeft,
  Margin,
  MarginHorizontal,
  MarginVertical,
  MarginTop,
  MarginRight,
  MarginBottom,
  MarginLeft,
  BackgroundColor,
  BorderRadius,
  BorderTopLeftRadius,
  BorderTopRightRadius,
  BorderBottomRightRadius,
  BorderBottomLeftRadius,
  BorderWidth,
  BorderTopWidth,
  BorderRightWidth,
  BorderBottomWidth,
  BorderLeftWidth,
  BorderColor,
  BorderTopColor,
  BorderRightColor,
  BorderBottomColor,
  BorderLeftColor,
  Opacity,
  Overflow,
  BoxShadow,
  Focusable,
  Cursor,
  Transform,
  Color,
  FontSize,
  FontWeight,
  FontStyle,
  TextDecorationLine,
  LetterSpacing,
  LineHeight,
  TextAlign,
  FontFamily,
};

// Pre-interned JSAtom table for O(1) array-indexed property dispatch (zero per-call hashing).
struct AtomTable {
  std::vector<JSAtom> owned_atoms;
  std::vector<StyleKey> style_lookup;

  // Frequently accessed non-style atoms
  JSAtom length = JS_ATOM_NULL;
  JSAtom style = JS_ATOM_NULL;
  JSAtom children = JS_ATOM_NULL;
  JSAtom anim_id = JS_ATOM_NULL;
  JSAtom anim_range = JS_ATOM_NULL;
  JSAtom translateX = JS_ATOM_NULL;
  JSAtom translateY = JS_ATOM_NULL;
  JSAtom scale = JS_ATOM_NULL;
  JSAtom rotate = JS_ATOM_NULL;
  JSAtom offsetX = JS_ATOM_NULL;
  JSAtom offsetY = JS_ATOM_NULL;
  JSAtom blurRadius = JS_ATOM_NULL;
  JSAtom spreadRadius = JS_ATOM_NULL;
  JSAtom color = JS_ATOM_NULL;
  JSAtom inset = JS_ATOM_NULL;
  JSAtom uri = JS_ATOM_NULL;
  JSAtom when = JS_ATOM_NULL;
  JSAtom of = JS_ATOM_NULL;
  JSAtom key = JS_ATOM_NULL;
  JSAtom else_key = JS_ATOM_NULL;
  JSAtom data = JS_ATOM_NULL;
  JSAtom renderItem = JS_ATOM_NULL;
  JSAtom itemHeight = JS_ATOM_NULL;
  JSAtom estimatedItemHeight = JS_ATOM_NULL;
  JSAtom stickToBottom = JS_ATOM_NULL;
  JSAtom overscan = JS_ATOM_NULL;
  JSAtom estimatedViewportHeight = JS_ATOM_NULL;
  JSAtom fallback = JS_ATOM_NULL;
  JSAtom value = JS_ATOM_NULL;

  void init(JSContext* ctx) {
    struct Entry {
      const char* name;
      StyleKey key;
    };
    static constexpr Entry kStyleEntries[] = {
        {"flex", StyleKey::Flex},
        {"flexGrow", StyleKey::FlexGrow},
        {"flexShrink", StyleKey::FlexShrink},
        {"flexDirection", StyleKey::FlexDirection},
        {"justifyContent", StyleKey::JustifyContent},
        {"alignItems", StyleKey::AlignItems},
        {"alignSelf", StyleKey::AlignSelf},
        {"flexWrap", StyleKey::FlexWrap},
        {"position", StyleKey::Position},
        {"top", StyleKey::Top},
        {"right", StyleKey::Right},
        {"bottom", StyleKey::Bottom},
        {"left", StyleKey::Left},
        {"zIndex", StyleKey::ZIndex},
        {"gap", StyleKey::Gap},
        {"rowGap", StyleKey::RowGap},
        {"columnGap", StyleKey::ColumnGap},
        {"width", StyleKey::Width},
        {"height", StyleKey::Height},
        {"minWidth", StyleKey::MinWidth},
        {"maxWidth", StyleKey::MaxWidth},
        {"minHeight", StyleKey::MinHeight},
        {"maxHeight", StyleKey::MaxHeight},
        {"padding", StyleKey::Padding},
        {"paddingHorizontal", StyleKey::PaddingHorizontal},
        {"paddingVertical", StyleKey::PaddingVertical},
        {"paddingTop", StyleKey::PaddingTop},
        {"paddingRight", StyleKey::PaddingRight},
        {"paddingBottom", StyleKey::PaddingBottom},
        {"paddingLeft", StyleKey::PaddingLeft},
        {"margin", StyleKey::Margin},
        {"marginHorizontal", StyleKey::MarginHorizontal},
        {"marginVertical", StyleKey::MarginVertical},
        {"marginTop", StyleKey::MarginTop},
        {"marginRight", StyleKey::MarginRight},
        {"marginBottom", StyleKey::MarginBottom},
        {"marginLeft", StyleKey::MarginLeft},
        {"backgroundColor", StyleKey::BackgroundColor},
        {"borderRadius", StyleKey::BorderRadius},
        {"borderTopLeftRadius", StyleKey::BorderTopLeftRadius},
        {"borderTopRightRadius", StyleKey::BorderTopRightRadius},
        {"borderBottomRightRadius", StyleKey::BorderBottomRightRadius},
        {"borderBottomLeftRadius", StyleKey::BorderBottomLeftRadius},
        {"borderWidth", StyleKey::BorderWidth},
        {"borderTopWidth", StyleKey::BorderTopWidth},
        {"borderRightWidth", StyleKey::BorderRightWidth},
        {"borderBottomWidth", StyleKey::BorderBottomWidth},
        {"borderLeftWidth", StyleKey::BorderLeftWidth},
        {"borderColor", StyleKey::BorderColor},
        {"borderTopColor", StyleKey::BorderTopColor},
        {"borderRightColor", StyleKey::BorderRightColor},
        {"borderBottomColor", StyleKey::BorderBottomColor},
        {"borderLeftColor", StyleKey::BorderLeftColor},
        {"opacity", StyleKey::Opacity},
        {"overflow", StyleKey::Overflow},
        {"boxShadow", StyleKey::BoxShadow},
        {"focusable", StyleKey::Focusable},
        {"cursor", StyleKey::Cursor},
        {"transform", StyleKey::Transform},
        {"color", StyleKey::Color},
        {"fontSize", StyleKey::FontSize},
        {"fontWeight", StyleKey::FontWeight},
        {"fontStyle", StyleKey::FontStyle},
        {"textDecorationLine", StyleKey::TextDecorationLine},
        {"letterSpacing", StyleKey::LetterSpacing},
        {"lineHeight", StyleKey::LineHeight},
        {"textAlign", StyleKey::TextAlign},
        {"fontFamily", StyleKey::FontFamily},
    };

    auto intern = [&](const char* name) -> JSAtom {
      JSAtom a = JS_NewAtom(ctx, name);
      owned_atoms.push_back(a);
      return a;
    };

    JSAtom max_atom = 0;
    std::vector<std::pair<JSAtom, StyleKey>> pairs;
    pairs.reserve(std::size(kStyleEntries));
    for (const auto& e : kStyleEntries) {
      JSAtom a = intern(e.name);
      max_atom = std::max(max_atom, a);
      pairs.emplace_back(a, e.key);
    }
    style_lookup.assign(static_cast<size_t>(max_atom) + 1, StyleKey::Unknown);
    for (const auto& [a, k] : pairs) {
      style_lookup[a] = k;
    }

    length = intern("length");
    style = intern("style");
    children = intern("children");
    anim_id = intern("__cppsh_anim_id");
    anim_range = intern("__cppsh_anim_range");
    translateX = intern("translateX");
    translateY = intern("translateY");
    scale = intern("scale");
    rotate = intern("rotate");
    offsetX = intern("offsetX");
    offsetY = intern("offsetY");
    blurRadius = intern("blurRadius");
    spreadRadius = intern("spreadRadius");
    color = intern("color");
    inset = intern("inset");
    uri = intern("uri");
    when = intern("when");
    of = intern("of");
    key = intern("key");
    else_key = intern("else");
    data = intern("data");
    renderItem = intern("renderItem");
    itemHeight = intern("itemHeight");
    estimatedItemHeight = intern("estimatedItemHeight");
    stickToBottom = intern("stickToBottom");
    overscan = intern("overscan");
    estimatedViewportHeight = intern("estimatedViewportHeight");
    fallback = intern("fallback");
    value = intern("value");
  }

  void destroy(JSContext* ctx) {
    for (JSAtom a : owned_atoms) {
      JS_FreeAtom(ctx, a);
    }
    owned_atoms.clear();
    style_lookup.clear();
  }

  [[nodiscard]] inline StyleKey lookup_style(JSAtom atom) const noexcept {
    return (atom < style_lookup.size()) ? style_lookup[atom] : StyleKey::Unknown;
  }
};

}  // namespace cppsh::detail
