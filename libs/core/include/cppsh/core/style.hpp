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

enum class TextAlign : uint8_t {
  Left = 0,
  Center = 1,
  Right = 2,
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
  Points font_size = 16.0f;
  FontWeight font_weight = FontWeight::Normal;
  std::optional<Points> line_height;
  TextAlign text_align = TextAlign::Left;
  std::string font_family;

  bool operator==(const TextStyle&) const = default;

  [[nodiscard]] bool metrics_equal(const TextStyle& other) const noexcept {
    return font_size == other.font_size && font_weight == other.font_weight &&
           line_height == other.line_height && text_align == other.text_align &&
           font_family == other.font_family;
  }
};

struct ViewStyle {
  Color background_color = Color::transparent();
  Points border_radius = 0.0f;
  Points border_width = 0.0f;
  Color border_color = Color::transparent();
  float opacity = 1.0f;
  Overflow overflow = Overflow::Visible;
  std::optional<BoxShadow> box_shadow;
  bool focusable = false;
  Cursor cursor = Cursor::Auto;

  constexpr bool operator==(const ViewStyle&) const = default;
};

struct Style {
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

  // Text (optional overrides; inherited from parent <Text> when unset)
  std::optional<Color> color;
  std::optional<Points> font_size;
  std::optional<FontWeight> font_weight;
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
           margin == o.margin && view.border_width == o.view.border_width;
  }

  [[nodiscard]] bool text_metrics_equal(const Style& o) const noexcept {
    return font_size == o.font_size && font_weight == o.font_weight &&
           line_height == o.line_height && text_align == o.text_align &&
           font_family == o.font_family;
  }
};

}  // namespace cppsh
