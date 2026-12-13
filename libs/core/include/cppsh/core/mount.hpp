#pragma once

#include "cppsh/core/ops.hpp"
#include "cppsh/core/style.hpp"
#include "cppsh/core/text.hpp"
#include "cppsh/core/types.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace cppsh {

enum class ViewKind : uint8_t {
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

struct MountCreateView {
  NodeId id = kInvalidNodeId;
  ViewKind kind = ViewKind::View;
};

struct MountInsertView {
  NodeId parent = kInvalidNodeId;
  NodeId child = kInvalidNodeId;
  uint32_t index = 0;
};

struct MountRemoveView {
  NodeId parent = kInvalidNodeId;
  NodeId child = kInvalidNodeId;
};

struct MountDestroyView {
  NodeId id = kInvalidNodeId;
};

struct MountSetFrame {
  NodeId id = kInvalidNodeId;
  Bounds frame;
};

struct MountSetViewStyle {
  NodeId id = kInvalidNodeId;
  ViewStyle style;
};

struct MountSetTextLayout {
  NodeId id = kInvalidNodeId;
  std::shared_ptr<const PreparedText> layout;
};

struct MountSetEventMask {
  NodeId id = kInvalidNodeId;
  EventMask mask;
};

struct MountSetScrollConfig {
  NodeId id = kInvalidNodeId;
  ScrollConfig config;
};

struct MountSetScrollContentSize {
  NodeId id = kInvalidNodeId;
  Size content_size;
};

struct MountSetInputProps {
  NodeId id = kInvalidNodeId;
  InputProps props;
};

struct InputRenderState {
  std::shared_ptr<const PreparedText> text_layout;
  bool showing_placeholder = false;
  bool focused = false;
  bool multiline = false;
  bool editable = true;
  Bounds caret_rect;
  std::vector<Bounds> selection_rects;
  Point scroll_offset;
  Size content_size;
  Edges padding;
  Color caret_color = Color::black();
  Color selection_color = Color::rgba(0.23f, 0.51f, 0.96f, 0.30f);
  std::string preedit;

  bool operator==(const InputRenderState& o) const {
    if (showing_placeholder != o.showing_placeholder || focused != o.focused ||
        multiline != o.multiline || editable != o.editable ||
        !caret_rect.approx_equal(o.caret_rect) || selection_rects != o.selection_rects ||
        scroll_offset != o.scroll_offset || content_size != o.content_size ||
        padding != o.padding || caret_color != o.caret_color ||
        selection_color != o.selection_color || preedit != o.preedit) {
      return false;
    }
    if (text_layout == o.text_layout) return true;
    if (!text_layout || !o.text_layout) return false;
    return *text_layout == *o.text_layout;
  }
};

struct MountSetInputState {
  NodeId id = kInvalidNodeId;
  InputRenderState state;
};

struct MountSetImageProps {
  NodeId id = kInvalidNodeId;
  ImageProps props;
};

struct MountSetIconProps {
  NodeId id = kInvalidNodeId;
  IconProps props;
};

struct MountSetOverlayProps {
  NodeId id = kInvalidNodeId;
  OverlayProps props;
};

struct MountSetWindowProps {
  NodeId id = kInvalidNodeId;
  WindowProps props;
};

struct MountSetNativeProps {
  NodeId id = kInvalidNodeId;
  NativeProps props;
};

struct MountSetWindowTitle {
  std::string title;
};

struct MountAnimOp {
  AnimOp anim;
};

struct MountSetPointerCapture {
  NodeId id = kInvalidNodeId;
  int32_t pointer_id = 1;
  bool captured = true;
};

struct MountSetFocus {
  NodeId id = kInvalidNodeId;  // kInvalidNodeId => clear focus
};

struct MountSetScrollOffset {
  NodeId id = kInvalidNodeId;
  Point offset;
  bool animated = false;
};

struct MountSetTextSelectable {
  NodeId id = kInvalidNodeId;
  bool selectable = false;
};

struct MountSetTextSelection {
  NodeId id = kInvalidNodeId;
  std::vector<Bounds> rects;
  Color color = Color::transparent();
};

struct MountShowMenu {
  uint64_t menu_id = 0;
  std::shared_ptr<const PopupMenuOptions> options;
};

struct MountCloseMenu {
  uint64_t menu_id = 0;
};

struct MountSetTooltip {
  NodeId id = kInvalidNodeId;
  std::optional<TooltipConfig> tooltip;
};

struct MountSetLayoutAnimation {
  NodeId id = kInvalidNodeId;
  LayoutAnimationConfig config;
};

using MountItem = std::variant<MountCreateView,
                               MountInsertView,
                               MountRemoveView,
                               MountDestroyView,
                               MountSetFrame,
                               MountSetViewStyle,
                               MountSetTextLayout,
                               MountSetEventMask,
                               MountSetScrollConfig,
                               MountSetScrollContentSize,
                               MountSetInputProps,
                               MountSetInputState,
                               MountSetImageProps,
                               MountSetIconProps,
                               MountSetOverlayProps,
                               MountSetWindowProps,
                               MountSetNativeProps,
                               MountSetWindowTitle,
                               MountAnimOp,
                               MountSetPointerCapture,
                               MountSetFocus,
                               MountSetScrollOffset,
                               MountSetTextSelectable,
                               MountSetTextSelection,
                               MountShowMenu,
                               MountCloseMenu,
                               MountSetTooltip,
                               MountSetLayoutAnimation>;

struct MountBatch {
  uint64_t commit_id = 0;
  std::vector<MountItem> items;

  [[nodiscard]] bool empty() const noexcept { return items.empty(); }
};

}  // namespace cppsh
