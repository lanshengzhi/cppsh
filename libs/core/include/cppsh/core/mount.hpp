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
                               MountSetTextSelection>;

struct MountBatch {
  uint64_t commit_id = 0;
  std::vector<MountItem> items;

  [[nodiscard]] bool empty() const noexcept { return items.empty(); }
};

}  // namespace cppsh
