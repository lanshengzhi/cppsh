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
  BackgroundImage,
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
  OutlineWidth,
  OutlineColor,
  OutlineOffset,
  Opacity,
  Overflow,
  BoxShadow,
  Transition,
  TransitionProperty,
  TransitionDuration,
  TransitionDelay,
  TransitionTimingFunction,
  Focusable,
  PointerEvents,
  Cursor,
  Transform,
  Color,
  FontSize,
  FontWeight,
  FontStyle,
  FontVariant,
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
  JSAtom stickyHeaderIndices = JS_ATOM_NULL;
  JSAtom overscan = JS_ATOM_NULL;
  JSAtom duration = JS_ATOM_NULL;
  JSAtom easing = JS_ATOM_NULL;
  JSAtom estimatedViewportHeight = JS_ATOM_NULL;
  JSAtom fallback = JS_ATOM_NULL;
  JSAtom value = JS_ATOM_NULL;

  // Hot event & geometry property atoms (avoid per-event JS_NewAtom / JS_DefinePropertyValueStr)
  JSAtom x = JS_ATOM_NULL;
  JSAtom y = JS_ATOM_NULL;
  JSAtom width = JS_ATOM_NULL;
  JSAtom height = JS_ATOM_NULL;
  JSAtom clientX = JS_ATOM_NULL;
  JSAtom clientY = JS_ATOM_NULL;
  JSAtom viewportWidth = JS_ATOM_NULL;
  JSAtom viewportHeight = JS_ATOM_NULL;
  JSAtom contentWidth = JS_ATOM_NULL;
  JSAtom contentHeight = JS_ATOM_NULL;
  JSAtom pageX = JS_ATOM_NULL;
  JSAtom pageY = JS_ATOM_NULL;
  JSAtom pagePosition = JS_ATOM_NULL;
  JSAtom animated = JS_ATOM_NULL;
  JSAtom index = JS_ATOM_NULL;
  JSAtom viewPosition = JS_ATOM_NULL;
  JSAtom align = JS_ATOM_NULL;
  JSAtom offset = JS_ATOM_NULL;
  JSAtom button = JS_ATOM_NULL;
  JSAtom buttons = JS_ATOM_NULL;
  JSAtom pointerId = JS_ATOM_NULL;
  JSAtom clickCount = JS_ATOM_NULL;
  JSAtom ctrl = JS_ATOM_NULL;
  JSAtom shift = JS_ATOM_NULL;
  JSAtom alt = JS_ATOM_NULL;
  JSAtom meta = JS_ATOM_NULL;
  JSAtom repeat = JS_ATOM_NULL;
  JSAtom target = JS_ATOM_NULL;
  JSAtom currentTarget = JS_ATOM_NULL;
  JSAtom defaultPrevented = JS_ATOM_NULL;
  JSAtom preventDefault = JS_ATOM_NULL;
  JSAtom stopPropagation = JS_ATOM_NULL;
  JSAtom setPointerCapture = JS_ATOM_NULL;
  JSAtom releasePointerCapture = JS_ATOM_NULL;
  JSAtom hasPointerCapture = JS_ATOM_NULL;
  JSAtom paths = JS_ATOM_NULL;
  JSAtom uris = JS_ATOM_NULL;
  JSAtom hasText = JS_ATOM_NULL;
  JSAtom hasImage = JS_ATOM_NULL;
  JSAtom textLength = JS_ATOM_NULL;
  JSAtom maximized = JS_ATOM_NULL;
  JSAtom fullscreen = JS_ATOM_NULL;
  JSAtom text = JS_ATOM_NULL;
  JSAtom dragging = JS_ATOM_NULL;
  JSAtom bounds = JS_ATOM_NULL;
  JSAtom pageBounds = JS_ATOM_NULL;
  JSAtom start = JS_ATOM_NULL;
  JSAtom end = JS_ATOM_NULL;
  JSAtom replaceStart = JS_ATOM_NULL;
  JSAtom replaceEnd = JS_ATOM_NULL;
  JSAtom content = JS_ATOM_NULL;
  JSAtom delay = JS_ATOM_NULL;
  JSAtom placement = JS_ATOM_NULL;
  JSAtom trapped = JS_ATOM_NULL;
  JSAtom restoreFocus = JS_ATOM_NULL;
  JSAtom autoFocus = JS_ATOM_NULL;
  JSAtom keys = JS_ATOM_NULL;
  JSAtom handler = JS_ATOM_NULL;
  JSAtom backgroundColor = JS_ATOM_NULL;
  JSAtom fontWeight = JS_ATOM_NULL;
  JSAtom underline = JS_ATOM_NULL;
  JSAtom borderRadius = JS_ATOM_NULL;
  JSAtom paddingHorizontal = JS_ATOM_NULL;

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
        {"backgroundImage", StyleKey::BackgroundImage},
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
        {"outlineWidth", StyleKey::OutlineWidth},
        {"outlineColor", StyleKey::OutlineColor},
        {"outlineOffset", StyleKey::OutlineOffset},
        {"opacity", StyleKey::Opacity},
        {"overflow", StyleKey::Overflow},
        {"boxShadow", StyleKey::BoxShadow},
        {"transition", StyleKey::Transition},
        {"transitionProperty", StyleKey::TransitionProperty},
        {"transitionDuration", StyleKey::TransitionDuration},
        {"transitionDelay", StyleKey::TransitionDelay},
        {"transitionTimingFunction", StyleKey::TransitionTimingFunction},
        {"focusable", StyleKey::Focusable},
        {"pointerEvents", StyleKey::PointerEvents},
        {"cursor", StyleKey::Cursor},
        {"transform", StyleKey::Transform},
        {"color", StyleKey::Color},
        {"fontSize", StyleKey::FontSize},
        {"fontWeight", StyleKey::FontWeight},
        {"fontStyle", StyleKey::FontStyle},
        {"fontVariant", StyleKey::FontVariant},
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
    stickyHeaderIndices = intern("stickyHeaderIndices");
    overscan = intern("overscan");
    duration = intern("duration");
    easing = intern("easing");
    estimatedViewportHeight = intern("estimatedViewportHeight");
    fallback = intern("fallback");
    value = intern("value");

    x = intern("x");
    y = intern("y");
    width = intern("width");
    height = intern("height");
    clientX = intern("clientX");
    clientY = intern("clientY");
    viewportWidth = intern("viewportWidth");
    viewportHeight = intern("viewportHeight");
    contentWidth = intern("contentWidth");
    contentHeight = intern("contentHeight");
    pageX = intern("pageX");
    pageY = intern("pageY");
    pagePosition = intern("pagePosition");
    animated = intern("animated");
    index = intern("index");
    viewPosition = intern("viewPosition");
    align = intern("align");
    offset = intern("offset");
    button = intern("button");
    buttons = intern("buttons");
    pointerId = intern("pointerId");
    clickCount = intern("clickCount");
    ctrl = intern("ctrl");
    shift = intern("shift");
    alt = intern("alt");
    meta = intern("meta");
    repeat = intern("repeat");
    target = intern("target");
    currentTarget = intern("currentTarget");
    defaultPrevented = intern("defaultPrevented");
    preventDefault = intern("preventDefault");
    stopPropagation = intern("stopPropagation");
    setPointerCapture = intern("setPointerCapture");
    releasePointerCapture = intern("releasePointerCapture");
    hasPointerCapture = intern("hasPointerCapture");
    paths = intern("paths");
    uris = intern("uris");
    hasText = intern("hasText");
    hasImage = intern("hasImage");
    textLength = intern("textLength");
    maximized = intern("maximized");
    fullscreen = intern("fullscreen");
    text = intern("text");
    dragging = intern("dragging");
    bounds = intern("bounds");
    pageBounds = intern("pageBounds");
    start = intern("start");
    end = intern("end");
    replaceStart = intern("replaceStart");
    replaceEnd = intern("replaceEnd");
    content = intern("content");
    delay = intern("delay");
    placement = intern("placement");
    trapped = intern("trapped");
    restoreFocus = intern("restoreFocus");
    autoFocus = intern("autoFocus");
    keys = intern("keys");
    handler = intern("handler");
    backgroundColor = intern("backgroundColor");
    fontWeight = intern("fontWeight");
    underline = intern("underline");
    borderRadius = intern("borderRadius");
    paddingHorizontal = intern("paddingHorizontal");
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
