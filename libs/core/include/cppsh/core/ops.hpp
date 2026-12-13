#pragma once

#include "cppsh/core/animation.hpp"
#include "cppsh/core/desktop.hpp"
#include "cppsh/core/extension.hpp"
#include "cppsh/core/style.hpp"
#include "cppsh/core/transition.hpp"
#include "cppsh/core/types.hpp"

#include <memory>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace cppsh {

struct ScrollConfig {
  bool horizontal = false;
  bool shows_indicator = true;
  bool smooth_wheel = true;

  constexpr bool operator==(const ScrollConfig&) const = default;
};

struct TextProps {
  int32_t number_of_lines = 0;  // 0 => unlimited
  EllipsizeMode ellipsize_mode = EllipsizeMode::Tail;
  std::optional<bool> selectable;  // nullopt => inherit from enclosing <Selectable> (false otherwise)
  std::optional<Color> selection_color;
  bool has_on_selection_change = false;

  constexpr bool operator==(const TextProps&) const = default;
};

struct SelectableProps {
  bool enabled = true;
  std::optional<Color> selection_color;
  bool has_on_selection_change = false;

  constexpr bool operator==(const SelectableProps&) const = default;
};

struct SelectionChangeEvent {
  NodeId scope_root = kInvalidNodeId;
  std::string text;
  Bounds bounds;
  bool has_bounds = false;
  bool dragging = false;
};

struct InputSelectionChangeEvent {
  NodeId id = kInvalidNodeId;
  uint32_t start = 0;  // UTF-16 code unit offset (inclusive)
  uint32_t end = 0;    // UTF-16 code unit offset (exclusive)

  constexpr bool operator==(const InputSelectionChangeEvent&) const = default;
};

struct InputHighlight {
  uint32_t start = 0;  // UTF-16 code unit offset (inclusive)
  uint32_t end = 0;    // UTF-16 code unit offset (exclusive)
  std::optional<Color> color;
  std::optional<Color> background_color;
  std::optional<FontWeight> font_weight;
  bool underline = false;
  Points border_radius = 0.0f;
  Points padding_x = 0.0f;

  bool operator==(const InputHighlight&) const = default;
};

struct TooltipConfig {
  std::string content;
  uint32_t delay_ms = 500;
  PopoverPlacement placement = PopoverPlacement::Top;

  bool operator==(const TooltipConfig&) const = default;
};

struct InputProps {
  std::string value;
  std::string placeholder;
  bool editable = true;
  bool secure_text_entry = false;
  bool multiline = false;
  bool auto_grow = true;
  std::optional<Points> max_height;
  Color color = Color::black();
  Color placeholder_color = Color::rgba(0.43f, 0.47f, 0.51f, 1.0f);
  Color selection_color = Color::rgba(0.23f, 0.51f, 0.96f, 0.30f);
  std::optional<Color> caret_color;
  Points font_size = 16.0f;
  FontWeight font_weight = FontWeight::Normal;
  FontStyle font_style = FontStyle::Normal;
  Points letter_spacing = 0.0f;
  std::optional<Points> line_height;
  TextAlign text_align = TextAlign::Left;
  std::string font_family;
  Edges padding;
  bool has_on_paste = false;
  bool has_on_selection_change = false;
  std::vector<InputHighlight> highlights;

  bool operator==(const InputProps&) const = default;
};

enum class ResizeMode : uint8_t {
  Cover = 0,
  Contain = 1,
  Stretch = 2,
  Center = 3,
};

struct ImageProps {
  std::string source;
  ResizeMode resize_mode = ResizeMode::Cover;
  std::optional<Color> tint_color;

  bool operator==(const ImageProps&) const = default;
};

struct IconProps {
  std::string source;
  Points size = 16.0f;
  ResizeMode resize_mode = ResizeMode::Contain;
  std::optional<Color> tint_color;

  bool operator==(const IconProps&) const = default;
};

struct OverlayProps {
  bool modal = true;
  bool dismiss_on_outside_press = true;
  Color backdrop_color = Color::rgba(0.0f, 0.0f, 0.0f, 0.35f);
  // When set (typically via <Popover> / non-modal <Overlay>), positions the overlay's content
  // relative to the anchor's viewport rect with automatic flipping and viewport clamping.
  NodeId anchor = kInvalidNodeId;
  PopoverPlacement placement = PopoverPlacement::BottomStart;
  Points offset = 6.0f;
  Points viewport_margin = 8.0f;

  bool operator==(const OverlayProps&) const = default;
};

struct WindowProps {
  std::string id;
  std::string title = "cppsh";
  Points width = 420.0f;
  Points height = 520.0f;
  std::optional<Points> x;
  std::optional<Points> y;
  bool has_on_bounds_change = false;
  bool is_primary = false;
  bool decorated = true;
  bool resizable = true;
  std::optional<bool> maximized;
  std::optional<bool> fullscreen;
  TitlebarStyle titlebar_style = TitlebarStyle::Default;
  Points titlebar_height = 0.0f;

  bool operator==(const WindowProps&) const = default;
};

struct NativeProps {
  std::string component;
  std::unordered_map<std::string, NativeValue> props;

  bool operator==(const NativeProps&) const = default;
};

struct KeyEvent {
  std::string key;
  bool ctrl = false;
  bool shift = false;
  bool alt = false;
  bool meta = false;
  bool repeat = false;
};

struct PointerEvent {
  Points x = 0.0f;
  Points y = 0.0f;
  Points client_x = 0.0f;
  Points client_y = 0.0f;
  int32_t button = 0;      // 0=primary, 1=middle, 2=secondary, -1=none (move)
  uint32_t buttons = 0;    // Bitmask: 1=primary, 2=secondary, 4=middle
  int32_t pointer_id = 1;  // Stable pointer identifier (default 1 for mouse)
  int32_t click_count = 1; // 1=single, 2=double, 3=triple click
  bool ctrl = false;
  bool shift = false;
  bool alt = false;
  bool meta = false;

  constexpr bool operator==(const PointerEvent&) const = default;
};

struct ContextMenuEvent {
  Points x = 0.0f;
  Points y = 0.0f;
  Points client_x = 0.0f;
  Points client_y = 0.0f;
  bool ctrl = false;
  bool shift = false;
  bool alt = false;
  bool meta = false;

  constexpr bool operator==(const ContextMenuEvent&) const = default;
};

// Pre-decoded static subtree blueprint for zero-decode O(1)-JS cloning.
struct TemplateNodeDef {
  bool is_text_fragment = false;
  Tag tag = Tag::View;
  Style style;
  bool has_style = false;
  std::string text;
  int32_t parent_index = -1;  // -1 for template root (index 0)
};

struct TemplateDef {
  std::vector<TemplateNodeDef> nodes;
};

struct OpCreateElement {
  NodeId id = kInvalidNodeId;
  Tag tag = Tag::View;
};

struct OpCreateText {
  NodeId id = kInvalidNodeId;
  std::string text;
};

struct OpCreateTemplate {
  NodeId base_id = kInvalidNodeId;
  std::vector<NodeId> ids;  // If empty, node i gets id = base_id + i
  std::shared_ptr<const TemplateDef> tmpl;
};

struct OpSetStyle {
  NodeId id = kInvalidNodeId;
  Style style;
};

// Optional per-state style overrides (resolved natively in Core without JS dispatch).
struct StateStyleSet {
  Style hover;
  Style active;
  Style focus;
  Style focus_within;
  Style focus_visible;
  Style disabled;
  bool has_hover = false;
  bool has_active = false;
  bool has_focus = false;
  bool has_focus_within = false;
  bool has_focus_visible = false;
  bool has_disabled = false;

  bool operator==(const StateStyleSet&) const = default;
};

struct OpSetStateStyles {
  NodeId id = kInvalidNodeId;
  std::shared_ptr<const StateStyleSet> styles;
};

struct OpSetDisabled {
  NodeId id = kInvalidNodeId;
  bool disabled = false;
};

struct OpShowMenu {
  uint64_t menu_id = 0;
  std::shared_ptr<const struct PopupMenuOptions> options;
};

struct OpCloseMenu {
  uint64_t menu_id = 0;  // 0 => close all popup menus
};

struct OpSetText {
  NodeId id = kInvalidNodeId;
  std::string text;
};

struct OpSetTextProps {
  NodeId id = kInvalidNodeId;
  TextProps props;
};

struct OpSetSelectableProps {
  NodeId id = kInvalidNodeId;
  SelectableProps props;
};

struct OpSetEventMask {
  NodeId id = kInvalidNodeId;
  EventMask mask;
};

struct OpSetScrollConfig {
  NodeId id = kInvalidNodeId;
  ScrollConfig config;
};

struct OpSetInputProps {
  NodeId id = kInvalidNodeId;
  InputProps props;
};

struct OpSetImageProps {
  NodeId id = kInvalidNodeId;
  ImageProps props;
};

struct OpSetIconProps {
  NodeId id = kInvalidNodeId;
  IconProps props;
};

struct OpSetOverlayProps {
  NodeId id = kInvalidNodeId;
  OverlayProps props;
};

struct OpSetWindowProps {
  NodeId id = kInvalidNodeId;
  WindowProps props;
};

struct OpSetNativeProps {
  NodeId id = kInvalidNodeId;
  NativeProps props;
};

struct OpInsertChild {
  NodeId parent = kInvalidNodeId;
  NodeId child = kInvalidNodeId;
  NodeId before = kInvalidNodeId;  // kInvalidNodeId => append at end
};

struct OpRemoveChild {
  NodeId parent = kInvalidNodeId;
  NodeId child = kInvalidNodeId;
};

struct OpDestroyNode {
  NodeId id = kInvalidNodeId;
};

struct OpSetWindowTitle {
  std::string title;
};

struct OpSetSlotOffset {
  NodeId id = kInvalidNodeId;
  Points top = 0.0f;
  Points height = 0.0f;
};

struct OpAnimation {
  AnimOp anim;
};

struct OpSetPointerCapture {
  NodeId id = kInvalidNodeId;
  int32_t pointer_id = 1;
  bool captured = true;
};

struct OpSetFocus {
  NodeId id = kInvalidNodeId;  // kInvalidNodeId => blur / clear focus
};

struct OpSetScrollOffset {
  NodeId id = kInvalidNodeId;
  Point offset;
  bool animated = false;
};

struct OpSetTooltip {
  NodeId id = kInvalidNodeId;
  std::optional<TooltipConfig> tooltip;
};

struct OpSetLayoutAnimation {
  NodeId id = kInvalidNodeId;
  LayoutAnimationConfig config;
};

using Op = std::variant<OpCreateElement,
                        OpCreateText,
                        OpCreateTemplate,
                        OpSetStyle,
                        OpSetStateStyles,
                        OpSetDisabled,
                        OpShowMenu,
                        OpCloseMenu,
                        OpSetText,
                        OpSetTextProps,
                        OpSetSelectableProps,
                        OpSetEventMask,
                        OpSetScrollConfig,
                        OpSetInputProps,
                        OpSetImageProps,
                        OpSetIconProps,
                        OpSetOverlayProps,
                        OpSetWindowProps,
                        OpSetNativeProps,
                        OpInsertChild,
                        OpRemoveChild,
                        OpDestroyNode,
                        OpSetWindowTitle,
                        OpSetSlotOffset,
                        OpAnimation,
                        OpSetPointerCapture,
                        OpSetFocus,
                        OpSetScrollOffset,
                        OpSetTooltip,
                        OpSetLayoutAnimation>;

}  // namespace cppsh
