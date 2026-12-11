#pragma once

#include "cppsh/core/mount.hpp"
#include "cppsh/core/ops.hpp"
#include "cppsh/core/style.hpp"
#include "cppsh/core/text.hpp"
#include "cppsh/core/types.hpp"

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <vector>

struct YGConfig;
struct YGNode;

namespace cppsh {

class Core {
 public:
  explicit Core(std::shared_ptr<TextEngine> text_engine = std::make_shared<FallbackTextEngine>());
  ~Core();

  Core(const Core&) = delete;
  Core& operator=(const Core&) = delete;

  void set_viewport(Size size);
  void set_window_size(NodeId window_id, Size size);
  [[nodiscard]] Size viewport() const noexcept { return viewport_; }

  void apply(std::span<const Op> ops);
  void apply(std::initializer_list<Op> ops) {
    for (const auto& op : ops) apply_op(op);
  }
  void apply_op(const Op& op);

  // Runs layout, diffs shadow tree against last mounted state, and emits minimal MountBatch.
  MountBatch commit();

  // Resets the entire shadow tree under kRootNodeId (for hot reload).
  // Queues removal & destruction of all mounted descendants to be emitted in the next commit().
  void reset();

  // Diagnostic inspection (useful for headless tests)
  [[nodiscard]] std::optional<Bounds> node_frame(NodeId id) const noexcept;
  [[nodiscard]] std::optional<Size> node_scroll_content_size(NodeId id) const noexcept;
  [[nodiscard]] std::optional<std::string> node_plain_text(NodeId id) const;
  [[nodiscard]] bool node_exists(NodeId id) const noexcept;

 private:
  enum class NodeKind : uint8_t {
    Element,
    TextFragment,
  };

  struct Node {
    NodeId id = kInvalidNodeId;
    NodeKind kind = NodeKind::Element;
    Tag tag = Tag::View;

    NodeId parent = kInvalidNodeId;
    std::vector<NodeId> children;

    // Style & element-specific data
    Style style;
    std::string text_content;  // For TextFragment
    EventMask event_mask;
    ScrollConfig scroll_config;
    InputProps input_props;
    ImageProps image_props;
    OverlayProps overlay_props;
    WindowProps window_props;
    NativeProps native_props;
    std::optional<Size> runtime_window_size;

    // Yoga layout node (null for TextFragment and inline nested <Text>)
    YGNode* yg_node = nullptr;
    // Detached layout root Yoga node (Tag::Scroll, Tag::Overlay, secondary Tag::Window)
    YGNode* content_yg_node = nullptr;

    // Text caching (only for root <Text> elements)
    AttributedText cached_attributed_text;
    bool text_dirty = false;

    // Mounted state for minimal diffing
    bool is_native_view = false;
    bool mounted = false;
    bool style_dirty = false;
    bool event_mask_dirty = false;
    bool scroll_config_dirty = false;
    bool input_props_dirty = false;
    bool image_props_dirty = false;
    bool overlay_props_dirty = false;
    bool window_props_dirty = false;
    bool native_props_dirty = false;
    bool children_dirty = false;

    Bounds last_frame;
    bool has_last_frame = false;
    ViewStyle last_view_style;
    EventMask last_event_mask;
    ScrollConfig last_scroll_config;
    Size last_scroll_content_size;
    bool has_last_scroll_content_size = false;
    InputProps last_input_props;
    bool has_last_input_props = false;
    ImageProps last_image_props;
    bool has_last_image_props = false;
    OverlayProps last_overlay_props;
    bool has_last_overlay_props = false;
    WindowProps last_window_props;
    bool has_last_window_props = false;
    NativeProps last_native_props;
    bool has_last_native_props = false;
    std::shared_ptr<const PreparedText> last_prepared_text;
    std::vector<NodeId> mounted_children;
  };

  struct PendingRemoval {
    NodeId parent = kInvalidNodeId;
    NodeId child = kInvalidNodeId;
  };

  Node* get_node(NodeId id) noexcept;
  const Node* get_node(NodeId id) const noexcept;
  Node& ensure_slot(NodeId id);

  bool is_inside_text(NodeId parent_id) const noexcept;
  NodeId find_enclosing_root_text(NodeId id) const noexcept;
  void mark_enclosing_text_dirty(NodeId id);

  void attach_yoga_node(Node& node);
  void detach_yoga_node(Node& node);
  void sync_yoga_style(Node& node);
  YGNode* child_yoga_container(Node& parent) noexcept;
  void rebuild_root_text(Node& root_text);
  void collect_text_spans(NodeId id, const TextStyle& inherited, std::vector<TextSpan>& out) const;
  void layout_detached_subtrees_recursive(NodeId id, Size active_viewport);

  void sync_mount_recursive(NodeId id, MountBatch& batch);

  static void measure_text_node(const YGNode* node,
                                float width,
                                int width_mode,
                                float height,
                                int height_mode,
                                float& out_w,
                                float& out_h);
  static void measure_input_node(const YGNode* node,
                                 float width,
                                 int width_mode,
                                 float height,
                                 int height_mode,
                                 float& out_w,
                                 float& out_h);

  std::shared_ptr<TextEngine> text_engine_;
  YGConfig* yg_config_ = nullptr;
  Size viewport_{480.0f, 640.0f};
  bool layout_dirty_ = true;

  std::vector<std::optional<Node>> slots_;
  std::vector<PendingRemoval> pending_removals_;
  std::vector<NodeId> pending_destroys_;

  std::optional<std::string> pending_window_title_;
  std::vector<AnimOp> pending_anim_ops_;
  uint64_t commit_counter_ = 0;
};

}  // namespace cppsh
