#pragma once

#include "cppsh/core/style.hpp"
#include "cppsh/core/types.hpp"

#include <string>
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

using Op = std::variant<OpCreateElement,
                        OpCreateText,
                        OpSetStyle,
                        OpSetText,
                        OpSetEventMask,
                        OpSetScrollConfig,
                        OpSetInputProps,
                        OpSetImageProps,
                        OpInsertChild,
                        OpRemoveChild,
                        OpDestroyNode,
                        OpSetWindowTitle>;

}  // namespace cppsh
