#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace cppsh {

using NodeId = uint32_t;
inline constexpr NodeId kInvalidNodeId = 0;
inline constexpr NodeId kRootNodeId = 1;

using Points = float;

enum class Tag : uint8_t {
  View = 0,
  Text = 1,
  Scroll = 2,
  Input = 3,
  Image = 4,
  Overlay = 5,
  Window = 6,
  Native = 7,
  Icon = 8,
  Selectable = 9,
};

enum class ColorScheme : uint8_t {
  Light = 0,
  Dark = 1,
};

enum class EasingKind : uint8_t {
  Linear = 0,
  EaseIn = 1,
  EaseOut = 2,
  EaseInOut = 3,
};

enum class PopoverPlacement : uint8_t {
  BottomStart = 0,
  Bottom = 1,
  BottomEnd = 2,
  TopStart = 3,
  Top = 4,
  TopEnd = 5,
  RightStart = 6,
  Right = 7,
  RightEnd = 8,
  LeftStart = 9,
  Left = 10,
  LeftEnd = 11,
};

struct Color {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;

  constexpr bool operator==(const Color&) const = default;

  [[nodiscard]] constexpr bool is_transparent() const noexcept { return a <= 0.0f; }

  static constexpr Color rgba(float r, float g, float b, float a = 1.0f) noexcept {
    return Color{r, g, b, a};
  }

  static constexpr Color transparent() noexcept { return Color{0.0f, 0.0f, 0.0f, 0.0f}; }
  static constexpr Color black() noexcept { return Color{0.0f, 0.0f, 0.0f, 1.0f}; }
  static constexpr Color white() noexcept { return Color{1.0f, 1.0f, 1.0f, 1.0f}; }

  // Parses #rgb, #rgba, #rrggbb, #rrggbbaa, rgb(...), rgba(...), or "transparent".
  static std::optional<Color> parse(std::string_view input) noexcept;
};

struct Point {
  Points x = 0.0f;
  Points y = 0.0f;

  constexpr bool operator==(const Point&) const = default;
};

struct Size {
  Points width = 0.0f;
  Points height = 0.0f;

  constexpr bool operator==(const Size&) const = default;
};

struct EnvState {
  Size window_size{480.0f, 640.0f};
  ColorScheme color_scheme = ColorScheme::Light;
  float scale_factor = 1.0f;

  constexpr bool operator==(const EnvState&) const = default;
};

struct ScrollMetrics {
  Points x = 0.0f;
  Points y = 0.0f;
  Points viewport_width = 0.0f;
  Points viewport_height = 0.0f;
  Points content_width = 0.0f;
  Points content_height = 0.0f;

  constexpr bool operator==(const ScrollMetrics&) const = default;
};

struct Bounds {
  Points x = 0.0f;
  Points y = 0.0f;
  Points width = 0.0f;
  Points height = 0.0f;

  constexpr bool operator==(const Bounds&) const = default;

  [[nodiscard]] bool approx_equal(const Bounds& other, float eps = 0.01f) const noexcept {
    return std::fabs(x - other.x) <= eps && std::fabs(y - other.y) <= eps &&
           std::fabs(width - other.width) <= eps && std::fabs(height - other.height) <= eps;
  }
};

struct NodeMeasure {
  Bounds bounds;
  Point page_position;

  constexpr bool operator==(const NodeMeasure&) const = default;
};

// Payload describing clipboard availability at the time of an <Input> paste gesture.
struct PasteEvent {
  bool has_text = false;
  bool has_image = false;
  uint32_t text_length = 0;  // UTF-8 byte length of clipboard text

  constexpr bool operator==(const PasteEvent&) const = default;
};

// Current geometry & presentation state of a <Window> reported by the platform shell.
struct WindowBounds {
  Points width = 0.0f;
  Points height = 0.0f;
  bool maximized = false;
  bool fullscreen = false;

  constexpr bool operator==(const WindowBounds&) const = default;
};

struct Edges {
  std::optional<Points> top;
  std::optional<Points> right;
  std::optional<Points> bottom;
  std::optional<Points> left;

  constexpr bool operator==(const Edges&) const = default;
};

struct BoxShadow {
  Points offset_x = 0.0f;
  Points offset_y = 0.0f;
  Points blur_radius = 0.0f;
  Points spread_radius = 0.0f;
  Color color = Color::transparent();
  bool inset = false;

  constexpr bool operator==(const BoxShadow&) const = default;
};

struct EventMask {
  uint32_t bits = 0;

  static constexpr uint32_t kNone = 0;
  static constexpr uint32_t kPress = 1u << 0;
  static constexpr uint32_t kChangeText = 1u << 1;
  static constexpr uint32_t kSubmit = 1u << 2;
  static constexpr uint32_t kScroll = 1u << 3;
  static constexpr uint32_t kDismiss = 1u << 4;
  static constexpr uint32_t kClose = 1u << 5;
  static constexpr uint32_t kNativeEvent = 1u << 6;
  static constexpr uint32_t kKeyDown = 1u << 7;
  static constexpr uint32_t kHoverIn = 1u << 8;
  static constexpr uint32_t kHoverOut = 1u << 9;
  static constexpr uint32_t kFocus = 1u << 10;
  static constexpr uint32_t kBlur = 1u << 11;
  static constexpr uint32_t kPointerDown = 1u << 12;
  static constexpr uint32_t kPointerMove = 1u << 13;
  static constexpr uint32_t kPointerUp = 1u << 14;
  static constexpr uint32_t kContextMenu = 1u << 15;
  static constexpr uint32_t kKeyUp = 1u << 16;
  static constexpr uint32_t kFileDrop = 1u << 17;
  static constexpr uint32_t kPaste = 1u << 18;
  static constexpr uint32_t kBoundsChange = 1u << 19;
  static constexpr uint32_t kNativeHover = 1u << 20;
  static constexpr uint32_t kNativeActive = 1u << 21;
  static constexpr uint32_t kSpanPress = 1u << 22;
  static constexpr uint32_t kSpanHover = 1u << 23;

  constexpr bool operator==(const EventMask&) const = default;

  [[nodiscard]] constexpr bool has(uint32_t flag) const noexcept { return (bits & flag) != 0; }
  constexpr void set(uint32_t flag, bool enabled) noexcept {
    if (enabled) {
      bits |= flag;
    } else {
      bits &= ~flag;
    }
  }
  [[nodiscard]] constexpr bool empty() const noexcept { return bits == 0; }
};

}  // namespace cppsh
