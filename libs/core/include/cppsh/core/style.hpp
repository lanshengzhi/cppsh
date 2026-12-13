#pragma once

#include "cppsh/core/types.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace cppsh {

enum class FlexDirection : uint8_t {
  Column = 0,
  Row = 1,
  ColumnReverse = 2,
  RowReverse = 3,
};

enum class JustifyContent : uint8_t {
  FlexStart = 0,
  Center = 1,
  FlexEnd = 2,
  SpaceBetween = 3,
  SpaceAround = 4,
  SpaceEvenly = 5,
};

enum class AlignItems : uint8_t {
  Stretch = 0,
  FlexStart = 1,
  Center = 2,
  FlexEnd = 3,
  Baseline = 4,
};

enum class AlignSelf : uint8_t {
  Auto = 0,
  Stretch = 1,
  FlexStart = 2,
  Center = 3,
  FlexEnd = 4,
  Baseline = 5,
};

enum class FlexWrap : uint8_t {
  NoWrap = 0,
  Wrap = 1,
  WrapReverse = 2,
};

enum class PositionType : uint8_t {
  Relative = 0,
  Absolute = 1,
};

enum class Overflow : uint8_t {
  Visible = 0,
  Hidden = 1,
};

enum class Cursor : uint8_t {
  Auto = 0,
  Default = 1,
  Pointer = 2,
  Text = 3,
  ColResize = 4,
  RowResize = 5,
  Grab = 6,
  Grabbing = 7,
  NotAllowed = 8,
};

enum class FontWeight : uint16_t {
  Normal = 400,
  Medium = 500,
  SemiBold = 600,
  Bold = 700,
};

enum class FontStyle : uint8_t {
  Normal = 0,
  Italic = 1,
};

enum class TextDecorationLine : uint8_t {
  None = 0,
  Underline = 1,
  LineThrough = 2,
  UnderlineLineThrough = 3,
};

enum class TextAlign : uint8_t {
  Left = 0,
  Center = 1,
  Right = 2,
};

enum class EllipsizeMode : uint8_t {
  Tail = 0,
  Middle = 1,
  Start = 2,
  Clip = 3,
};

struct Dimension {
  enum class Unit : uint8_t {
    Undefined = 0,
    Auto = 1,
    Points = 2,
    Percent = 3,
  };

  Unit unit = Unit::Undefined;
  float value = 0.0f;

  constexpr bool operator==(const Dimension&) const = default;

  static constexpr Dimension undefined() noexcept { return Dimension{Unit::Undefined, 0.0f}; }
  static constexpr Dimension auto_dim() noexcept { return Dimension{Unit::Auto, 0.0f}; }
  static constexpr Dimension points(float v) noexcept { return Dimension{Unit::Points, v}; }
  static constexpr Dimension percent(float v) noexcept { return Dimension{Unit::Percent, v}; }
};

struct TextStyle {
  Color color = Color::black();
  Color background_color = Color::transparent();
  Points font_size = 16.0f;
  FontWeight font_weight = FontWeight::Normal;
  FontStyle font_style = FontStyle::Normal;
  TextDecorationLine text_decoration_line = TextDecorationLine::None;
  Points letter_spacing = 0.0f;
  std::optional<Points> line_height;
  TextAlign text_align = TextAlign::Left;
  std::string font_family;
  // Visual-only inline pill background insets/corner radius (does not affect text metrics).
  Points bg_padding_x = 0.0f;
  Points bg_radius = 0.0f;

  bool operator==(const TextStyle&) const = default;

  [[nodiscard]] bool metrics_equal(const TextStyle& other) const noexcept {
    return font_size == other.font_size && font_weight == other.font_weight &&
           font_style == other.font_style && letter_spacing == other.letter_spacing &&
           line_height == other.line_height && text_align == other.text_align &&
           font_family == other.font_family;
  }
};

struct BorderWidths {
  Points top = 0.0f;
  Points right = 0.0f;
  Points bottom = 0.0f;
  Points left = 0.0f;

  constexpr bool operator==(const BorderWidths&) const = default;
  [[nodiscard]] constexpr bool any() const noexcept {
    return top > 0.0f || right > 0.0f || bottom > 0.0f || left > 0.0f;
  }
  static constexpr BorderWidths all(Points w) noexcept { return {w, w, w, w}; }
};

struct BorderColors {
  Color top = Color::transparent();
  Color right = Color::transparent();
  Color bottom = Color::transparent();
  Color left = Color::transparent();

  constexpr bool operator==(const BorderColors&) const = default;
  [[nodiscard]] constexpr bool any_visible() const noexcept {
    return !top.is_transparent() || !right.is_transparent() || !bottom.is_transparent() ||
           !left.is_transparent();
  }
  static constexpr BorderColors all(Color c) noexcept { return {c, c, c, c}; }
};

struct BorderRadii {
  Points top_left = 0.0f;
  Points top_right = 0.0f;
  Points bottom_right = 0.0f;
  Points bottom_left = 0.0f;

  constexpr bool operator==(const BorderRadii&) const = default;
  [[nodiscard]] constexpr bool any() const noexcept {
    return top_left > 0.0f || top_right > 0.0f || bottom_right > 0.0f || bottom_left > 0.0f;
  }
  static constexpr BorderRadii all(Points r) noexcept { return {r, r, r, r}; }
};

struct ViewStyle {
  Color background_color = Color::transparent();
  BorderRadii border_radii;
  BorderWidths border_widths;
  BorderColors border_colors;
  float opacity = 1.0f;
  Overflow overflow = Overflow::Visible;
  std::optional<BoxShadow> box_shadow;
  bool focusable = false;
  Cursor cursor = Cursor::Auto;

  constexpr bool operator==(const ViewStyle&) const = default;
};

enum StyleExplicitBit : uint32_t {
  kExplicitFlexDirection = 1u << 0,
  kExplicitJustifyContent = 1u << 1,
  kExplicitAlignItems = 1u << 2,
  kExplicitAlignSelf = 1u << 3,
  kExplicitFlexWrap = 1u << 4,
  kExplicitPosition = 1u << 5,
  kExplicitZIndex = 1u << 6,
  kExplicitBackgroundColor = 1u << 7,
  kExplicitBorderRadii = 1u << 8,
  kExplicitBorderWidths = 1u << 9,
  kExplicitBorderColors = 1u << 10,
  kExplicitOpacity = 1u << 11,
  kExplicitOverflow = 1u << 12,
  kExplicitBoxShadow = 1u << 13,
  kExplicitFocusable = 1u << 14,
  kExplicitCursor = 1u << 15,
  kExplicitTextDecorationLine = 1u << 16,
};

struct Style {
  // Bitmask of non-optional fields explicitly set in a style object (used by state-style merging).
  uint32_t explicit_mask = 0;

  // Layout (Flexbox & Positioning)
  std::optional<float> flex;
  std::optional<float> flex_grow;
  std::optional<float> flex_shrink;
  FlexDirection flex_direction = FlexDirection::Column;
  JustifyContent justify_content = JustifyContent::FlexStart;
  AlignItems align_items = AlignItems::Stretch;
  AlignSelf align_self = AlignSelf::Auto;
  FlexWrap flex_wrap = FlexWrap::NoWrap;

  PositionType position = PositionType::Relative;
  Dimension top = Dimension::undefined();
  Dimension right = Dimension::undefined();
  Dimension bottom = Dimension::undefined();
  Dimension left = Dimension::undefined();
  int32_t z_index = 0;

  std::optional<Points> gap;
  std::optional<Points> row_gap;
  std::optional<Points> column_gap;

  Dimension width = Dimension::undefined();
  Dimension height = Dimension::undefined();
  Dimension min_width = Dimension::undefined();
  Dimension max_width = Dimension::undefined();
  Dimension min_height = Dimension::undefined();
  Dimension max_height = Dimension::undefined();

  Edges padding;
  Edges margin;

  // Visual
  ViewStyle view;

  // Text (optional overrides; inherited from parent <Text>/<Span> when unset)
  std::optional<Color> color;
  std::optional<Color> inline_background_color;
  std::optional<Points> font_size;
  std::optional<FontWeight> font_weight;
  std::optional<FontStyle> font_style;
  std::optional<TextDecorationLine> text_decoration_line;
  std::optional<Points> letter_spacing;
  std::optional<Points> line_height;
  std::optional<TextAlign> text_align;
  std::optional<std::string> font_family;

  bool operator==(const Style&) const = default;

  [[nodiscard]] bool layout_equals(const Style& o) const noexcept {
    return flex == o.flex && flex_grow == o.flex_grow && flex_shrink == o.flex_shrink &&
           flex_direction == o.flex_direction && justify_content == o.justify_content &&
           align_items == o.align_items && align_self == o.align_self &&
           flex_wrap == o.flex_wrap && position == o.position && top == o.top &&
           right == o.right && bottom == o.bottom && left == o.left && gap == o.gap &&
           row_gap == o.row_gap && column_gap == o.column_gap && width == o.width &&
           height == o.height && min_width == o.min_width && max_width == o.max_width &&
           min_height == o.min_height && max_height == o.max_height && padding == o.padding &&
           margin == o.margin && view.border_widths == o.view.border_widths;
  }

  [[nodiscard]] bool text_metrics_equal(const Style& o) const noexcept {
    return font_size == o.font_size && font_weight == o.font_weight &&
           font_style == o.font_style && letter_spacing == o.letter_spacing &&
           line_height == o.line_height && text_align == o.text_align &&
           font_family == o.font_family;
  }

  // Overlays `over`'s explicitly-set properties on top of `base` (for hover/active/focus/disabled).
  [[nodiscard]] Style merged_with(const Style& over) const noexcept {
    Style out = *this;
    out.explicit_mask |= over.explicit_mask;
    if (over.flex.has_value()) out.flex = over.flex;
    if (over.flex_grow.has_value()) out.flex_grow = over.flex_grow;
    if (over.flex_shrink.has_value()) out.flex_shrink = over.flex_shrink;
    if (over.explicit_mask & kExplicitFlexDirection) out.flex_direction = over.flex_direction;
    if (over.explicit_mask & kExplicitJustifyContent) out.justify_content = over.justify_content;
    if (over.explicit_mask & kExplicitAlignItems) out.align_items = over.align_items;
    if (over.explicit_mask & kExplicitAlignSelf) out.align_self = over.align_self;
    if (over.explicit_mask & kExplicitFlexWrap) out.flex_wrap = over.flex_wrap;
    if (over.explicit_mask & kExplicitPosition) out.position = over.position;
    if (over.top.unit != Dimension::Unit::Undefined) out.top = over.top;
    if (over.right.unit != Dimension::Unit::Undefined) out.right = over.right;
    if (over.bottom.unit != Dimension::Unit::Undefined) out.bottom = over.bottom;
    if (over.left.unit != Dimension::Unit::Undefined) out.left = over.left;
    if (over.explicit_mask & kExplicitZIndex) out.z_index = over.z_index;
    if (over.gap.has_value()) out.gap = over.gap;
    if (over.row_gap.has_value()) out.row_gap = over.row_gap;
    if (over.column_gap.has_value()) out.column_gap = over.column_gap;
    if (over.width.unit != Dimension::Unit::Undefined) out.width = over.width;
    if (over.height.unit != Dimension::Unit::Undefined) out.height = over.height;
    if (over.min_width.unit != Dimension::Unit::Undefined) out.min_width = over.min_width;
    if (over.max_width.unit != Dimension::Unit::Undefined) out.max_width = over.max_width;
    if (over.min_height.unit != Dimension::Unit::Undefined) out.min_height = over.min_height;
    if (over.max_height.unit != Dimension::Unit::Undefined) out.max_height = over.max_height;
    if (over.padding.top.has_value()) out.padding.top = over.padding.top;
    if (over.padding.right.has_value()) out.padding.right = over.padding.right;
    if (over.padding.bottom.has_value()) out.padding.bottom = over.padding.bottom;
    if (over.padding.left.has_value()) out.padding.left = over.padding.left;
    if (over.margin.top.has_value()) out.margin.top = over.margin.top;
    if (over.margin.right.has_value()) out.margin.right = over.margin.right;
    if (over.margin.bottom.has_value()) out.margin.bottom = over.margin.bottom;
    if (over.margin.left.has_value()) out.margin.left = over.margin.left;

    if (over.explicit_mask & kExplicitBackgroundColor) {
      out.view.background_color = over.view.background_color;
      out.inline_background_color = over.inline_background_color;
    }
    if (over.explicit_mask & kExplicitBorderRadii) out.view.border_radii = over.view.border_radii;
    if (over.explicit_mask & kExplicitBorderWidths) out.view.border_widths = over.view.border_widths;
    if (over.explicit_mask & kExplicitBorderColors) out.view.border_colors = over.view.border_colors;
    if (over.explicit_mask & kExplicitOpacity) out.view.opacity = over.view.opacity;
    if (over.explicit_mask & kExplicitOverflow) out.view.overflow = over.view.overflow;
    if (over.explicit_mask & kExplicitBoxShadow) out.view.box_shadow = over.view.box_shadow;
    if (over.explicit_mask & kExplicitFocusable) out.view.focusable = over.view.focusable;
    if (over.explicit_mask & kExplicitCursor) out.view.cursor = over.view.cursor;

    if (over.color.has_value()) out.color = over.color;
    if (over.inline_background_color.has_value()) out.inline_background_color = over.inline_background_color;
    if (over.font_size.has_value()) out.font_size = over.font_size;
    if (over.font_weight.has_value()) out.font_weight = over.font_weight;
    if (over.font_style.has_value()) out.font_style = over.font_style;
    if (over.explicit_mask & kExplicitTextDecorationLine) out.text_decoration_line = over.text_decoration_line;
    if (over.letter_spacing.has_value()) out.letter_spacing = over.letter_spacing;
    if (over.line_height.has_value()) out.line_height = over.line_height;
    if (over.text_align.has_value()) out.text_align = over.text_align;
    if (over.font_family.has_value()) out.font_family = over.font_family;
    return out;
  }
};

}  // namespace cppsh
