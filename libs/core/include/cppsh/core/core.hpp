#pragma once

#include "cppsh/core/input_editor.hpp"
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
#include <variant>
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
  void set_scale_factor(float scale);
  [[nodiscard]] Size viewport() const noexcept { return viewport_; }

  void apply(std::span<const Op> ops);
  void apply(std::initializer_list<Op> ops) {
    for (const auto& op : ops) apply_op(op);
  }
  void apply_op(const Op& op);

  // Runs incremental layout, diffs only dirty subtrees/nodes, and emits minimal MountBatch.
  MountBatch commit();

  // Resets the entire shadow tree under kRootNodeId (for hot reload).
  void reset();

  // Scoped text selection (<Text selectable> / <Selectable>); never triggers Yoga or Pango shaping.
  void handle_pointer_down(NodeId hit_node, const PointerEvent& ev);
  void handle_pointer_move(NodeId hit_node, const PointerEvent& ev);
  void handle_pointer_up(NodeId hit_node, const PointerEvent& ev);
  void clear_selection();
  [[nodiscard]] bool is_selecting(int32_t pointer_id) const noexcept;
  [[nodiscard]] bool has_selection() const noexcept;
  [[nodiscard]] NodeId selection_scope_root() const noexcept { return selection_.scope_root; }
  [[nodiscard]] std::string selected_text() const;

  // Diagnostic & layout geometry inspection (Engine thread)
  [[nodiscard]] std::optional<Bounds> node_frame(NodeId id) const noexcept;
  [[nodiscard]] const Style* node_style(NodeId id) const noexcept;
  [[nodiscard]] std::optional<Point> node_viewport_origin(NodeId id) const noexcept;
  [[nodiscard]] std::optional<NodeMeasure> node_measure(NodeId id) const noexcept;
  [[nodiscard]] std::optional<Size> node_scroll_content_size(NodeId id) const noexcept;
  [[nodiscard]] std::optional<Point> node_scroll_offset(NodeId id) const noexcept;
  [[nodiscard]] std::optional<ScrollMetrics> node_scroll_metrics(NodeId id) const noexcept;
  [[nodiscard]] bool node_scroll_is_horizontal(NodeId id) const noexcept;
  void record_scroll_offset(NodeId id, Point offset);
  [[nodiscard]] std::optional<std::string> node_plain_text(NodeId id) const;
  [[nodiscard]] bool node_exists(NodeId id) const noexcept;
  [[nodiscard]] size_t node_count() const noexcept;

  // Custom-drawn <Input> editing & caret geometry (Engine thread)
  [[nodiscard]] bool is_input_node(NodeId id) const noexcept;
  [[nodiscard]] bool input_has_on_paste(NodeId id) const noexcept;
  void set_keyboard_focus_modality(bool keyboard);
  void set_focused_node(NodeId id);

  // Native interaction state styles (hover/active/focus/disabled) resolved on the Engine thread.
  void set_node_hovered(NodeId id, bool hovered);
  void set_node_pressed(NodeId id, bool pressed);
  void set_node_disabled(NodeId id, bool disabled);
  [[nodiscard]] bool is_node_disabled(NodeId id) const noexcept;
  [[nodiscard]] bool node_wants_hover(NodeId id) const noexcept;
  [[nodiscard]] bool node_wants_active(NodeId id) const noexcept;

  InputEditResult handle_input_key_down(NodeId id, const KeyEvent& ev);
  InputEditResult handle_input_paste(NodeId id, std::string_view text);
  bool handle_input_ime_preedit(NodeId id, std::string_view preedit, uint32_t cursor_bytes);
  InputEditResult handle_input_ime_commit(NodeId id, std::string_view text);
  bool handle_input_pointer_down(NodeId id,
                                 Points local_x,
                                 Points local_y,
                                 bool shift,
                                 int click_count = 1);
  bool handle_input_pointer_move(NodeId id, Points local_x, Points local_y);
  void handle_input_pointer_up(NodeId id);
  bool handle_input_scroll(NodeId id, Points dx, Points dy);
  // Hit-tests an inline <Span onPress> inside a <Text> paragraph (layout-local coordinates).
  [[nodiscard]] NodeId hit_test_span(NodeId text_node, Points local_x, Points local_y) const;
  // Updates native hover state for inline <Span hoverStyle> children of a <Text> paragraph.
  void handle_span_hover(NodeId text_node, Points local_x, Points local_y, bool inside);
  // Consumes any pending selection-change event produced during the latest turn (Engine thread).
  [[nodiscard]] std::optional<SelectionChangeEvent> take_pending_selection_event();
  [[nodiscard]] std::vector<InputSelectionChangeEvent> take_pending_input_selection_events();

  [[nodiscard]] std::optional<Bounds> node_caret_rect(
      NodeId id,
      const InputProps* override_props = nullptr);
  [[nodiscard]] std::optional<std::string> input_text(NodeId id) const;
  [[nodiscard]] std::optional<std::pair<uint32_t, uint32_t>> input_selection(
      NodeId id) const noexcept;
  bool set_input_selection(NodeId id,
                           uint32_t start_utf16,
                           uint32_t end_utf16,
                           const InputProps* override_props = nullptr);
  InputEditResult insert_input_text(NodeId id,
                                    std::string_view text,
                                    std::optional<uint32_t> replace_start_utf16 = std::nullopt,
                                    std::optional<uint32_t> replace_end_utf16 = std::nullopt,
                                    const InputProps* override_props = nullptr);

 private:
  enum class NodeKind : uint8_t {
    Element,
    TextFragment,
  };

  struct TextExtra {
    TextProps props;
    AttributedText cached_attributed_text;
    std::shared_ptr<const PreparedText> last_prepared_text;
    bool last_emitted_selectable = false;
    bool has_emitted_selectable = false;
    bool has_interactive_spans = false;
    bool has_hover_spans = false;
    NodeId hovered_span = kInvalidNodeId;
  };

  struct ScrollExtra {
    ScrollConfig config;
    ScrollConfig last_config;
    Size last_content_size;
    bool has_last_content_size = false;
    Point last_scroll_offset;
    bool has_last_scroll_offset = false;
  };

  struct InputExtra {
    InputProps props;
    InputProps last_props;
    bool has_last_props = false;

    InputEditor editor;
    std::shared_ptr<const PreparedText> prepared_text;
    Size content_size;
    InputRenderState last_render_state;
    bool has_last_render_state = false;
    bool focused = false;
    bool layout_dirty = true;
    bool color_dirty = false;
    bool render_dirty = true;
    bool scroll_to_caret = false;
    bool has_reported_selection = false;
    std::pair<uint32_t, uint32_t> last_reported_selection{0, 0};
  };

  struct ImageExtra {
    ImageProps props;
    ImageProps last_props;
    std::optional<Color> prop_tint_color;
    bool has_last_props = false;
  };

  struct IconExtra {
    IconProps props;
    IconProps last_props;
    std::optional<Color> prop_tint_color;
    bool has_last_props = false;
  };

  struct OverlayExtra {
    OverlayProps props;
    OverlayProps last_props;
    bool has_last_props = false;
    Bounds popover_frame;
  };

  struct WindowExtra {
    WindowProps props;
    WindowProps last_props;
    bool has_last_props = false;
    std::optional<Size> runtime_size;
  };

  struct NativeExtra {
    NativeProps props;
    NativeProps last_props;
    bool has_last_props = false;
  };

  struct SelectableExtra {
    SelectableProps props;
  };

  struct InteractionExtra {
    Style base_style;
    std::shared_ptr<const StateStyleSet> state_styles;
    std::optional<TooltipConfig> tooltip;
    std::optional<TooltipConfig> last_emitted_tooltip;
    bool tooltip_dirty = false;
    LayoutAnimationConfig layout_animation;
    LayoutAnimationConfig last_emitted_layout_animation;
    bool layout_animation_dirty = false;
    bool hovered = false;
    bool pressed = false;
    bool focused = false;
    bool focus_within = false;
    bool focus_visible = false;
    bool disabled = false;
  };

  using ExtraData = std::variant<std::monostate,
                                 TextExtra,
                                 ScrollExtra,
                                 InputExtra,
                                 ImageExtra,
                                 IconExtra,
                                 OverlayExtra,
                                 WindowExtra,
                                 NativeExtra,
                                 SelectableExtra>;

  // Slim Node layout: cold tag-specific props live in `extra` (null for plain View).
  struct Node {
    NodeId id = kInvalidNodeId;
    NodeKind kind = NodeKind::Element;
    Tag tag = Tag::View;

    NodeId parent = kInvalidNodeId;
    std::vector<NodeId> children;

    Style style;
    std::string text_content;  // TextFragment only
    EventMask event_mask;

    YGNode* yg_node = nullptr;
    YGNode* content_yg_node = nullptr;

    std::unique_ptr<ExtraData> extra;
    // On-demand interaction state styles sidecar (independent of tag-specific `extra`).
    std::unique_ptr<InteractionExtra> interaction;

    // Optional absolute slot positioning override (used by virtualized <List> without extra wrappers)
    bool has_slot_offset = false;
    Points slot_top = 0.0f;
    Points slot_height = 0.0f;

    // Mounted & diff state
    Bounds last_frame;
    ViewStyle last_view_style;
    EventMask last_event_mask;
    std::vector<NodeId> mounted_children;

    bool is_native_view : 1 = false;
    bool mounted : 1 = false;
    bool has_last_frame : 1 = false;
    bool style_dirty : 1 = false;
    bool event_mask_dirty : 1 = false;
    bool extra_dirty : 1 = false;
    bool children_dirty : 1 = false;
    bool text_dirty : 1 = false;
    bool text_layout_dirty : 1 = false;
    bool text_color_dirty : 1 = false;
    bool subtree_dirty : 1 = false;
    bool in_dirty_nodes : 1 = false;
    bool in_dirty_texts : 1 = false;
    // <Scroll> with auto height + a points maxHeight sizes to its content (clamped).
    bool intrinsic_scroll : 1 = false;
  };

  struct PendingRemoval {
    NodeId parent = kInvalidNodeId;
    NodeId child = kInvalidNodeId;
  };

  Node* get_node(NodeId id) noexcept;
  const Node* get_node(NodeId id) const noexcept;
  Node& ensure_slot(NodeId id);

  template <typename T>
  T& ensure_extra(Node& node) {
    if (!node.extra) {
      node.extra = std::make_unique<ExtraData>(std::in_place_type<T>);
    } else if (!std::holds_alternative<T>(*node.extra)) {
      node.extra->emplace<T>();
    }
    return std::get<T>(*node.extra);
  }

  template <typename T>
  T* get_extra(Node& node) noexcept {
    if (!node.extra) return nullptr;
    return std::get_if<T>(node.extra.get());
  }

  template <typename T>
  const T* get_extra(const Node& node) const noexcept {
    if (!node.extra) return nullptr;
    return std::get_if<T>(node.extra.get());
  }

  InteractionExtra& ensure_interaction(Node& node) {
    if (!node.interaction) node.interaction = std::make_unique<InteractionExtra>();
    return *node.interaction;
  }

  void mark_dirty_node(NodeId id);
  void mark_subtree_dirty(NodeId id);
  void mark_dirty_text(NodeId id);

  void apply_effective_style(Node& node, const Style& next);
  void recompute_interactive_style(Node& node);

  bool is_inside_text(NodeId parent_id) const noexcept;
  NodeId find_enclosing_root_text(NodeId id) const noexcept;
  void mark_enclosing_text_dirty(NodeId id, bool color_only);

  void attach_yoga_node(Node& node);
  void detach_yoga_node(Node& node);
  void sync_yoga_style(Node& node);
  YGNode* child_yoga_container(Node& parent) noexcept;
  void rebuild_root_text(Node& root_text);
  void collect_text_spans(NodeId id,
                          NodeId owner_element,
                          const TextStyle& inherited,
                          NodeId& last_span_owner,
                          std::vector<TextSpan>& out) const;
  void layout_detached_subtrees_recursive(NodeId id, Size active_viewport);
  void position_anchored_popover(Node& node, Size active_viewport);
  [[nodiscard]] NodeId hit_test_span_owner(NodeId text_node, Points local_x, Points local_y) const;

  void emit_node_updates(Node& node, bool check_frame, MountBatch& batch);
  void reconcile_children(Node& node, MountBatch& batch);
  void sync_mount_recursive(NodeId id, bool parent_layout_changed, MountBatch& batch);
  static Edges resolve_input_padding(const Node& node) noexcept;
  static Size resolve_input_inner_size(const Node& node, const Bounds& frame) noexcept;
  void refresh_input_layout(Node& node, const Bounds& frame, bool force_layout);
  InputRenderState build_input_render_state(const Node& node,
                                            const InputExtra& ix,
                                            const Bounds& frame) const;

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

  struct SelectionPoint {
    NodeId text_node = kInvalidNodeId;
    uint32_t byte_offset = 0;

    constexpr bool operator==(const SelectionPoint&) const = default;
  };

  struct SelectionVisual {
    std::vector<Bounds> rects;
    Color color = Color::transparent();

    bool operator==(const SelectionVisual&) const = default;
  };

  enum class SelectionGranularity : uint8_t {
    Character = 0,
    Word = 1,
    Line = 2,
  };

  struct SelectionState {
    NodeId scope_root = kInvalidNodeId;
    SelectionPoint anchor;
    SelectionPoint anchor_end;  // Non-equal to anchor when granularity is Word/Line
    SelectionPoint focus;
    SelectionGranularity granularity = SelectionGranularity::Character;
    bool dragging = false;
    int32_t pointer_id = 1;
    Point scroll_shift{};
    std::unordered_map<NodeId, SelectionVisual> active_visuals;
    bool last_notified_empty = true;
    std::string last_notified_text;
    bool last_notified_has_bounds = false;
    Bounds last_notified_bounds;
    bool last_notified_dragging = false;
  };

  bool is_text_node_selectable(const Node& node) const noexcept;
  bool is_node_descendant_of(NodeId id, NodeId ancestor) const noexcept;
  void mark_descendant_texts_extra_dirty(NodeId root_id);
  NodeId find_selection_scope(NodeId id) const noexcept;
  void collect_scope_text_nodes(NodeId scope_root, std::vector<NodeId>& out) const;
  Color effective_selection_color(NodeId text_id, NodeId scope_root) const noexcept;
  std::optional<SelectionPoint> hit_test_scope(NodeId scope_root,
                                               Point vp_pt,
                                               Point scroll_shift,
                                               bool char_box) const;
  void recompute_selection_visuals();
  void notify_selection_change(NodeId cleared_scope = kInvalidNodeId);
  void queue_selection_update(NodeId id, std::vector<Bounds> rects, Color color);
  void invalidate_selection_for_node(NodeId id);

  std::shared_ptr<TextEngine> text_engine_;
  YGConfig* yg_config_ = nullptr;
  Size viewport_{480.0f, 640.0f};
  bool layout_dirty_ = true;
  bool has_unmounted_nodes_ = false;
  bool has_detached_roots_ = false;

  std::vector<std::optional<Node>> slots_;
  std::vector<NodeId> dirty_nodes_;
  std::vector<NodeId> dirty_texts_;
  std::vector<NodeId> intrinsic_scrolls_;
  std::vector<PendingRemoval> pending_removals_;
  std::vector<NodeId> pending_destroys_;

  std::optional<std::string> pending_window_title_;
  std::optional<NodeId> pending_focus_;
  NodeId focused_node_ = kInvalidNodeId;
  bool keyboard_focus_modality_ = false;
  std::vector<AnimOp> pending_anim_ops_;
  std::vector<OpSetPointerCapture> pending_pointer_captures_;
  std::vector<OpSetScrollOffset> pending_scroll_offsets_;
  std::vector<MountSetTextSelection> pending_selection_updates_;
  std::vector<MountItem> pending_menu_ops_;
  std::optional<SelectionChangeEvent> pending_selection_event_;
  std::vector<InputSelectionChangeEvent> pending_input_selection_events_;
  SelectionState selection_;
  uint32_t selectable_container_count_ = 0;
  uint64_t commit_counter_ = 0;
};

}  // namespace cppsh
