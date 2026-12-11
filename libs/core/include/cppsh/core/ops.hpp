#pragma once

#include "cppsh/core/animation.hpp"
#include "cppsh/core/extension.hpp"
#include "cppsh/core/style.hpp"
#include "cppsh/core/types.hpp"

#include <string>
#include <unordered_map>
#include <variant>

namespace cppsh {

struct ScrollConfig {
  bool horizontal = false;
  bool shows_indicator = true;

  constexpr bool operator==(const ScrollConfig&) const = default;
};

struct InputProps {
  std::string value;
  std::string placeholder;
  bool editable = true;
  bool secure_text_entry = false;
  Color color = Color::black();
  Color placeholder_color = Color::rgba(0.43f, 0.47f, 0.51f, 1.0f);
  Points font_size = 16.0f;
  FontWeight font_weight = FontWeight::Normal;
  Edges padding;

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

  bool operator==(const ImageProps&) const = default;
};

struct OverlayProps {
  bool modal = true;
  bool dismiss_on_outside_press = true;
  Color backdrop_color = Color::rgba(0.0f, 0.0f, 0.0f, 0.35f);

  bool operator==(const OverlayProps&) const = default;
};

struct WindowProps {
  std::string id;
  std::string title = "cppsh";
  Points width = 420.0f;
  Points height = 520.0f;
  bool is_primary = false;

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
};

struct OpCreateElement {
  NodeId id = kInvalidNodeId;
  Tag tag = Tag::View;
};

struct OpCreateText {
  NodeId id = kInvalidNodeId;
  std::string text;
};

struct OpSetStyle {
  NodeId id = kInvalidNodeId;
  Style style;
};

struct OpSetText {
  NodeId id = kInvalidNodeId;
  std::string text;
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

struct OpAnimation {
  AnimOp anim;
};

using Op = std::variant<OpCreateElement,
                        OpCreateText,
                        OpSetStyle,
                        OpSetText,
                        OpSetEventMask,
                        OpSetScrollConfig,
                        OpSetInputProps,
                        OpSetImageProps,
                        OpSetOverlayProps,
                        OpSetWindowProps,
                        OpSetNativeProps,
                        OpInsertChild,
                        OpRemoveChild,
                        OpDestroyNode,
                        OpSetWindowTitle,
                        OpAnimation>;

}  // namespace cppsh
