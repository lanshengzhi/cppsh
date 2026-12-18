#pragma once

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "cppsh/core/core.hpp"
#include "cppsh/core/style.hpp"
#include "cppsh/core/types.hpp"
#include "cppsh/js/runtime.hpp"

namespace cppsh {

// Immutable element-tree snapshot produced on the Engine thread and consumed read-only by
// DevTools UI on the GTK main thread (or serialized to JSON by --dump-tree).
struct InspectedNode {
  NodeId id = kInvalidNodeId;
  NodeId parent = kInvalidNodeId;
  Tag tag = Tag::View;
  std::optional<std::string> test_id;
  std::optional<std::string> text;
  std::optional<std::string> placeholder;
  Bounds frame{};           // Parent-relative Yoga frame
  Bounds viewport_frame{};  // Viewport-space frame (includes scroll offset & popover anchor)
  Style style{};
  bool focused = false;
  bool disabled = false;
  bool scrollable = false;
  Point scroll_offset{};
  Size scroll_content_size{};
  std::vector<NodeId> children;
};

struct InspectionSnapshot {
  uint64_t commit_id = 0;
  NodeId root_id = kRootNodeId;
  NodeId focused_id = kInvalidNodeId;
  std::vector<InspectedNode> nodes;
  std::unordered_map<NodeId, size_t> by_id;

  [[nodiscard]] const InspectedNode* find(NodeId id) const noexcept;
  // Returns the top-most visible element at viewport coordinates (x, y), or kInvalidNodeId.
  [[nodiscard]] NodeId hit_test(float x, float y) const noexcept;
  [[nodiscard]] std::string to_json() const;
};

// Must be called on the Engine thread. Returns a snapshot that can be shared across threads.
[[nodiscard]] std::shared_ptr<const InspectionSnapshot> build_inspection_snapshot(
    const Core& core, const JsRuntime& js, uint64_t commit_id = 0);

}  // namespace cppsh
