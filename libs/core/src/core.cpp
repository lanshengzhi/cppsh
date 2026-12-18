#include "cppsh/core/core.hpp"

#include <yoga/Yoga.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace cppsh {

namespace {

constexpr Color kDefaultSelectionColor = Color::rgba(0.231f, 0.510f, 0.965f, 0.35f);

YGFlexDirection to_yg(FlexDirection d) noexcept {
  switch (d) {
    case FlexDirection::Column:
      return YGFlexDirectionColumn;
    case FlexDirection::Row:
      return YGFlexDirectionRow;
    case FlexDirection::ColumnReverse:
      return YGFlexDirectionColumnReverse;
    case FlexDirection::RowReverse:
      return YGFlexDirectionRowReverse;
  }
  return YGFlexDirectionColumn;
}

YGJustify to_yg(JustifyContent j) noexcept {
  switch (j) {
    case JustifyContent::FlexStart:
      return YGJustifyFlexStart;
    case JustifyContent::Center:
      return YGJustifyCenter;
    case JustifyContent::FlexEnd:
      return YGJustifyFlexEnd;
    case JustifyContent::SpaceBetween:
      return YGJustifySpaceBetween;
    case JustifyContent::SpaceAround:
      return YGJustifySpaceAround;
    case JustifyContent::SpaceEvenly:
      return YGJustifySpaceEvenly;
  }
  return YGJustifyFlexStart;
}

YGAlign to_yg(AlignItems a) noexcept {
  switch (a) {
    case AlignItems::Stretch:
      return YGAlignStretch;
    case AlignItems::FlexStart:
      return YGAlignFlexStart;
    case AlignItems::Center:
      return YGAlignCenter;
    case AlignItems::FlexEnd:
      return YGAlignFlexEnd;
    case AlignItems::Baseline:
      return YGAlignBaseline;
  }
  return YGAlignStretch;
}

YGAlign to_yg(AlignSelf a) noexcept {
  switch (a) {
    case AlignSelf::Auto:
      return YGAlignAuto;
    case AlignSelf::Stretch:
      return YGAlignStretch;
    case AlignSelf::FlexStart:
      return YGAlignFlexStart;
    case AlignSelf::Center:
      return YGAlignCenter;
    case AlignSelf::FlexEnd:
      return YGAlignFlexEnd;
    case AlignSelf::Baseline:
      return YGAlignBaseline;
  }
  return YGAlignAuto;
}

YGWrap to_yg(FlexWrap w) noexcept {
  switch (w) {
    case FlexWrap::NoWrap:
      return YGWrapNoWrap;
    case FlexWrap::Wrap:
      return YGWrapWrap;
    case FlexWrap::WrapReverse:
      return YGWrapWrapReverse;
  }
  return YGWrapNoWrap;
}

ViewKind to_view_kind(Tag tag) noexcept {
  switch (tag) {
    case Tag::View:
      return ViewKind::View;
    case Tag::Text:
      return ViewKind::Text;
    case Tag::Scroll:
      return ViewKind::Scroll;
    case Tag::Input:
      return ViewKind::Input;
    case Tag::Image:
      return ViewKind::Image;
    case Tag::Overlay:
      return ViewKind::Overlay;
    case Tag::Window:
      return ViewKind::Window;
    case Tag::Native:
      return ViewKind::Native;
    case Tag::Icon:
      return ViewKind::Icon;
    case Tag::Selectable:
      return ViewKind::Selectable;
  }
  return ViewKind::View;
}

void apply_edges(YGNodeRef node,
                 const Edges& edges,
                 void (*set_fn)(YGNodeRef, YGEdge, float)) noexcept {
  auto set_one = [&](YGEdge edge, const std::optional<Points>& val) {
    set_fn(node, edge, val.has_value() ? *val : YGUndefined);
  };
  set_one(YGEdgeTop, edges.top);
  set_one(YGEdgeRight, edges.right);
  set_one(YGEdgeBottom, edges.bottom);
  set_one(YGEdgeLeft, edges.left);
}

void apply_dimension(YGNodeRef node,
                     const Dimension& dim,
                     void (*set_pt)(YGNodeRef, float),
                     void (*set_pct)(YGNodeRef, float),
                     void (*set_auto)(YGNodeRef)) noexcept {
  switch (dim.unit) {
    case Dimension::Unit::Undefined:
      set_pt(node, YGUndefined);
      break;
    case Dimension::Unit::Auto:
      if (set_auto) {
        set_auto(node);
      } else {
        set_pt(node, YGUndefined);
      }
      break;
    case Dimension::Unit::Points:
      set_pt(node, dim.value);
      break;
    case Dimension::Unit::Percent:
      set_pct(node, dim.value);
      break;
  }
}

void apply_position_edge(YGNodeRef node, YGEdge edge, const Dimension& dim) noexcept {
  switch (dim.unit) {
    case Dimension::Unit::Undefined:
      YGNodeStyleSetPosition(node, edge, YGUndefined);
      break;
    case Dimension::Unit::Auto:
      YGNodeStyleSetPositionAuto(node, edge);
      break;
    case Dimension::Unit::Points:
      YGNodeStyleSetPosition(node, edge, dim.value);
      break;
    case Dimension::Unit::Percent:
      YGNodeStyleSetPositionPercent(node, edge, dim.value);
      break;
  }
}

}  // namespace

Core::Core(std::shared_ptr<TextEngine> text_engine)
    : text_engine_(std::move(text_engine)), yg_config_(YGConfigNew()) {
  if (!text_engine_) {
    text_engine_ = std::make_shared<FallbackTextEngine>();
  }
  YGConfigSetPointScaleFactor(yg_config_, 1.0f);
  YGConfigSetContext(yg_config_, this);

  Node& root = ensure_slot(kRootNodeId);
  root.id = kRootNodeId;
  root.kind = NodeKind::Element;
  root.tag = Tag::View;
  root.is_native_view = true;
  root.mounted = true;
  attach_yoga_node(root);
  YGNodeStyleSetWidth(root.yg_node, viewport_.width);
  YGNodeStyleSetHeight(root.yg_node, viewport_.height);
  YGNodeStyleSetFlexDirection(root.yg_node, YGFlexDirectionColumn);
}

Core::~Core() {
  for (auto& slot : slots_) {
    if (slot.has_value()) {
      detach_yoga_node(*slot);
    }
  }
  if (yg_config_ != nullptr) {
    YGConfigFree(yg_config_);
    yg_config_ = nullptr;
  }
}

Core::Node* Core::get_node(NodeId id) noexcept {
  if (id == kInvalidNodeId || id >= slots_.size()) return nullptr;
  if (!slots_[id].has_value()) return nullptr;
  return &(*slots_[id]);
}

const Core::Node* Core::get_node(NodeId id) const noexcept {
  if (id == kInvalidNodeId || id >= slots_.size()) return nullptr;
  if (!slots_[id].has_value()) return nullptr;
  return &(*slots_[id]);
}

Core::Node& Core::ensure_slot(NodeId id) {
  if (id >= slots_.size()) {
    slots_.resize(static_cast<size_t>(id) + 1);
  }
  if (!slots_[id].has_value()) {
    slots_[id].emplace();
    slots_[id]->id = id;
  }
  return *slots_[id];
}

void Core::mark_subtree_dirty(NodeId id) {
  NodeId cur = id;
  while (cur != kInvalidNodeId) {
    Node* n = get_node(cur);
    if (!n || n->subtree_dirty) break;
    n->subtree_dirty = true;
    cur = n->parent;
  }
}

void Core::mark_dirty_node(NodeId id) {
  Node* n = get_node(id);
  if (!n) return;
  if (!n->in_dirty_nodes) {
    n->in_dirty_nodes = true;
    dirty_nodes_.push_back(id);
  }
  mark_subtree_dirty(id);
}

void Core::mark_dirty_text(NodeId id) {
  Node* n = get_node(id);
  if (!n) return;
  if (!n->in_dirty_texts) {
    n->in_dirty_texts = true;
    dirty_texts_.push_back(id);
  }
  mark_dirty_node(id);
}

void Core::set_viewport(Size size) {
  if (viewport_ == size) return;
  viewport_ = size;
  if (Node* root = get_node(kRootNodeId)) {
    if (root->yg_node) {
      YGNodeStyleSetWidth(root->yg_node, viewport_.width);
      YGNodeStyleSetHeight(root->yg_node, viewport_.height);
    }
  }
  layout_dirty_ = true;
  mark_subtree_dirty(kRootNodeId);
}

void Core::set_window_size(NodeId window_id, Size size) {
  if (window_id == kRootNodeId) {
    set_viewport(size);
    return;
  }
  Node* node = get_node(window_id);
  if (!node || node->tag != Tag::Window) return;
  auto& wx = ensure_extra<WindowExtra>(*node);
  if (wx.runtime_size.has_value() && *wx.runtime_size == size) return;
  wx.runtime_size = size;
  layout_dirty_ = true;
  mark_subtree_dirty(window_id);
}

void Core::set_scale_factor(float scale) {
  if (scale <= 0.0f || !std::isfinite(scale)) return;
  YGConfigSetPointScaleFactor(yg_config_, scale);
  if (text_engine_) {
    text_engine_->set_scale_factor(scale);
  }
  layout_dirty_ = true;
  mark_subtree_dirty(kRootNodeId);
}

void Core::reset() {
  if (Node* root = get_node(kRootNodeId)) {
    if (root->yg_node) {
      YGNodeRemoveAllChildren(root->yg_node);
    }
    for (NodeId cid : root->mounted_children) {
      pending_removals_.push_back(PendingRemoval{kRootNodeId, cid});
    }
    root->children.clear();
    root->mounted_children.clear();
    root->children_dirty = true;
    root->subtree_dirty = true;
  }

  for (size_t i = kRootNodeId + 1; i < slots_.size(); ++i) {
    if (!slots_[i].has_value()) continue;
    auto& node = *slots_[i];
    if (node.mounted && node.is_native_view) {
      pending_destroys_.push_back(node.id);
    }
    detach_yoga_node(node);
    slots_[i].reset();
  }
  slots_.resize(static_cast<size_t>(kRootNodeId) + 1);
  dirty_nodes_.clear();
  dirty_texts_.clear();
  pending_pointer_captures_.clear();
  pending_scroll_offsets_.clear();
  pending_focus_.reset();
  focused_node_ = kInvalidNodeId;
  keyboard_focus_modality_ = false;
  pending_selection_updates_.clear();
  pending_selection_event_.reset();
  pending_input_selection_events_.clear();
  selection_ = SelectionState{};
  selectable_container_count_ = 0;
  has_unmounted_nodes_ = false;
  has_detached_roots_ = false;
  layout_dirty_ = true;
}

bool Core::is_inside_text(NodeId parent_id) const noexcept {
  NodeId cur = parent_id;
  while (cur != kInvalidNodeId) {
    const Node* n = get_node(cur);
    if (!n) break;
    if (n->kind == NodeKind::Element && n->tag == Tag::Text) {
      return true;
    }
    cur = n->parent;
  }
  return false;
}

NodeId Core::find_enclosing_root_text(NodeId id) const noexcept {
  NodeId cur = id;
  NodeId top_text = kInvalidNodeId;
  while (cur != kInvalidNodeId) {
    const Node* n = get_node(cur);
    if (!n) break;
    if (n->kind == NodeKind::Element && n->tag == Tag::Text) {
      top_text = cur;
    }
    cur = n->parent;
  }
  return top_text;
}

void Core::mark_enclosing_text_dirty(NodeId id, bool color_only) {
  NodeId root_text_id = find_enclosing_root_text(id);
  if (root_text_id == kInvalidNodeId) return;
  if (Node* rt = get_node(root_text_id)) {
    rt->text_dirty = true;
    if (color_only) {
      rt->text_color_dirty = true;
    } else {
      rt->text_layout_dirty = true;
      if (rt->yg_node) {
        YGNodeMarkDirty(rt->yg_node);
      }
      layout_dirty_ = true;
    }
    mark_dirty_text(root_text_id);
  }
}

YGNode* Core::child_yoga_container(Node& parent) noexcept {
  if (parent.content_yg_node != nullptr) {
    return parent.content_yg_node;
  }
  return parent.yg_node;
}

void Core::attach_yoga_node(Node& node) {
  if (node.yg_node != nullptr) return;
  node.yg_node = YGNodeNewWithConfig(yg_config_);
  if (node.tag == Tag::Text) {
    YGNodeSetContext(node.yg_node, reinterpret_cast<void*>(static_cast<uintptr_t>(node.id)));
    YGNodeSetMeasureFunc(
        node.yg_node,
        [](const YGNode* yg_node,
           float width,
           YGMeasureMode width_mode,
           float height,
           YGMeasureMode height_mode) -> YGSize {
          float out_w = 0.0f;
          float out_h = 0.0f;
          Core::measure_text_node(yg_node,
                                  width,
                                  static_cast<int>(width_mode),
                                  height,
                                  static_cast<int>(height_mode),
                                  out_w,
                                  out_h);
          return YGSize{out_w, out_h};
        });
  } else if (node.tag == Tag::Input) {
    YGNodeSetContext(node.yg_node, reinterpret_cast<void*>(static_cast<uintptr_t>(node.id)));
    YGNodeSetMeasureFunc(
        node.yg_node,
        [](const YGNode* yg_node,
           float width,
           YGMeasureMode width_mode,
           float height,
           YGMeasureMode height_mode) -> YGSize {
          float out_w = 0.0f;
          float out_h = 0.0f;
          Core::measure_input_node(yg_node,
                                   width,
                                   static_cast<int>(width_mode),
                                   height,
                                   static_cast<int>(height_mode),
                                   out_w,
                                   out_h);
          return YGSize{out_w, out_h};
        });
  } else if (node.tag == Tag::Scroll || node.tag == Tag::Overlay || node.tag == Tag::Window) {
    node.content_yg_node = YGNodeNewWithConfig(yg_config_);
    has_detached_roots_ = true;
  }
  sync_yoga_style(node);
}

void Core::detach_yoga_node(Node& node) {
  if (node.content_yg_node != nullptr) {
    YGNodeRemoveAllChildren(node.content_yg_node);
    YGNodeFree(node.content_yg_node);
    node.content_yg_node = nullptr;
  }
  if (node.yg_node == nullptr) return;
  YGNodeRemoveAllChildren(node.yg_node);
  YGNodeSetContext(node.yg_node, nullptr);
  YGNodeFree(node.yg_node);
  node.yg_node = nullptr;
}

void Core::measure_text_node(const YGNode* yg_node,
                             float width,
                             int width_mode,
                             float /*height*/,
                             int /*height_mode*/,
                             float& out_w,
                             float& out_h) {
  auto* core = static_cast<Core*>(YGConfigGetContext(YGNodeGetConfig(const_cast<YGNode*>(yg_node))));
  NodeId id = static_cast<NodeId>(reinterpret_cast<uintptr_t>(YGNodeGetContext(yg_node)));
  if (!core || id == kInvalidNodeId) {
    out_w = 0.0f;
    out_h = 0.0f;
    return;
  }
  Node* node = core->get_node(id);
  if (!node) {
    out_w = 0.0f;
    out_h = 0.0f;
    return;
  }
  if (node->text_dirty) {
    core->rebuild_root_text(*node);
  }
  auto* tx = core->get_extra<TextExtra>(*node);
  if (!tx) {
    out_w = 0.0f;
    out_h = 0.0f;
    return;
  }

  Points max_w = 0.0f;
  auto mode = static_cast<YGMeasureMode>(width_mode);
  if (mode == YGMeasureModeExactly || mode == YGMeasureModeAtMost) {
    if (std::isfinite(width) && width > 0.0f) {
      max_w = width;
    }
  }

  Size measured = core->text_engine_->measure(tx->cached_attributed_text, max_w);
  out_w = (mode == YGMeasureModeExactly && std::isfinite(width)) ? width : measured.width;
  out_h = measured.height;
}

Edges Core::resolve_input_padding(const Node& node) noexcept {
  Edges e;
  e.top = node.style.padding.top.value_or(6.0f);
  e.right = node.style.padding.right.value_or(10.0f);
  e.bottom = node.style.padding.bottom.value_or(6.0f);
  e.left = node.style.padding.left.value_or(10.0f);
  return e;
}

Size Core::resolve_input_inner_size(const Node& node, const Bounds& frame) noexcept {
  Edges pad = resolve_input_padding(node);
  const auto& bw = node.style.view.border_widths;
  Points iw = std::max(0.0f, frame.width - *pad.left - *pad.right - bw.left - bw.right);
  Points ih = std::max(0.0f, frame.height - *pad.top - *pad.bottom - bw.top - bw.bottom);
  return Size{iw, ih};
}

void Core::measure_input_node(const YGNode* yg_node,
                              float width,
                              int width_mode,
                              float height,
                              int height_mode,
                              float& out_w,
                              float& out_h) {
  auto* core = static_cast<Core*>(YGConfigGetContext(YGNodeGetConfig(const_cast<YGNode*>(yg_node))));
  NodeId id = static_cast<NodeId>(reinterpret_cast<uintptr_t>(YGNodeGetContext(yg_node)));
  Points font_size = 16.0f;
  std::optional<Points> explicit_lh;
  bool multiline = false;
  bool auto_grow = true;
  const Node* node = (core && id != kInvalidNodeId) ? core->get_node(id) : nullptr;
  const InputExtra* ix = node ? core->get_extra<InputExtra>(*node) : nullptr;
  if (ix) {
    font_size = ix->props.font_size;
    explicit_lh = ix->props.line_height;
    multiline = ix->props.multiline;
    auto_grow = ix->props.auto_grow;
  }

  Points single_line_h = explicit_lh.value_or(std::ceil(font_size * 1.4f));
  auto wmode = static_cast<YGMeasureMode>(width_mode);
  auto hmode = static_cast<YGMeasureMode>(height_mode);

  if (!multiline || !auto_grow || !ix || !core || !core->text_engine_) {
    out_w = (wmode == YGMeasureModeExactly && std::isfinite(width)) ? width : 160.0f;
    out_h = (hmode == YGMeasureModeExactly && std::isfinite(height)) ? height : single_line_h;
    return;
  }

  Points avail_w = 0.0f;
  if ((wmode == YGMeasureModeExactly || wmode == YGMeasureModeAtMost) && std::isfinite(width) &&
      width > 0.0f) {
    avail_w = width;
  }

  bool showing_placeholder = false;
  AttributedText attr = ix->editor.build_display_text(ix->props, showing_placeholder);
  Size measured{0.0f, 0.0f};
  if (!attr.empty()) {
    measured = core->text_engine_->measure(attr, avail_w);
  }
  Points content_h = std::max(single_line_h, std::ceil(measured.height));

  if (wmode == YGMeasureModeExactly && std::isfinite(width)) {
    out_w = width;
  } else if (wmode == YGMeasureModeAtMost && std::isfinite(width)) {
    out_w = std::min(width, std::max(160.0f, std::ceil(measured.width)));
  } else {
    out_w = std::max(160.0f, std::ceil(measured.width));
  }

  if (hmode == YGMeasureModeExactly && std::isfinite(height)) {
    out_h = height;
  } else if (hmode == YGMeasureModeAtMost && std::isfinite(height)) {
    out_h = std::min(height, content_h);
  } else {
    out_h = content_h;
  }
}

void Core::sync_yoga_style(Node& node) {
  if (!node.yg_node) return;
  YGNodeRef yg = node.yg_node;
  const Style& s = node.style;

  bool is_primary_window = false;
  if (node.tag == Tag::Window) {
    if (const auto* wx = get_extra<WindowExtra>(node)) {
      is_primary_window = wx->props.is_primary;
    }
  }

  if (node.tag == Tag::Overlay || (node.tag == Tag::Window && !is_primary_window)) {
    YGNodeStyleSetPositionType(yg, YGPositionTypeAbsolute);
    YGNodeStyleSetWidth(yg, 0.0f);
    YGNodeStyleSetHeight(yg, 0.0f);
  } else if (node.tag == Tag::Window && is_primary_window) {
    YGNodeStyleSetPositionType(yg, YGPositionTypeRelative);
    YGNodeStyleSetFlex(yg, 1.0f);
  } else {
    if (node.has_slot_offset) {
      YGNodeStyleSetPositionType(yg, YGPositionTypeAbsolute);
      YGNodeStyleSetPosition(yg, YGEdgeTop, node.slot_top);
      YGNodeStyleSetPosition(yg, YGEdgeLeft, 0.0f);
      YGNodeStyleSetPosition(yg, YGEdgeRight, 0.0f);
      YGNodeStyleSetPosition(yg, YGEdgeBottom, YGUndefined);
    } else {
      YGNodeStyleSetPositionType(
          yg, s.position == PositionType::Absolute ? YGPositionTypeAbsolute : YGPositionTypeRelative);
      apply_position_edge(yg, YGEdgeTop, s.top);
      apply_position_edge(yg, YGEdgeRight, s.right);
      apply_position_edge(yg, YGEdgeBottom, s.bottom);
      apply_position_edge(yg, YGEdgeLeft, s.left);
    }

    if (s.flex.has_value()) {
      YGNodeStyleSetFlex(yg, *s.flex);
    } else {
      YGNodeStyleSetFlex(yg, YGUndefined);
      YGNodeStyleSetFlexGrow(yg, s.flex_grow.value_or(YGUndefined));
      YGNodeStyleSetFlexShrink(yg, s.flex_shrink.value_or(YGUndefined));
    }

    YGNodeStyleSetAlignSelf(yg, to_yg(s.align_self));

    if (node.id != kRootNodeId) {
      Dimension eff_w = s.width;
      Dimension eff_h = s.height;
      if (node.tag == Tag::Icon) {
        Points icon_sz = 16.0f;
        if (const auto* ic = get_extra<IconExtra>(node)) {
          icon_sz = ic->props.size;
        }
        if (icon_sz > 0.0f) {
          if (eff_w.unit == Dimension::Unit::Undefined) eff_w = Dimension::points(icon_sz);
          if (eff_h.unit == Dimension::Unit::Undefined) eff_h = Dimension::points(icon_sz);
        }
      }
      apply_dimension(
          yg, eff_w, YGNodeStyleSetWidth, YGNodeStyleSetWidthPercent, YGNodeStyleSetWidthAuto);
      if (node.has_slot_offset && node.slot_height > 0.0f) {
        YGNodeStyleSetHeight(yg, node.slot_height);
      } else {
        apply_dimension(yg,
                        eff_h,
                        YGNodeStyleSetHeight,
                        YGNodeStyleSetHeightPercent,
                        YGNodeStyleSetHeightAuto);
      }
    }
    apply_dimension(
        yg, s.min_width, YGNodeStyleSetMinWidth, YGNodeStyleSetMinWidthPercent, nullptr);
    apply_dimension(
        yg, s.max_width, YGNodeStyleSetMaxWidth, YGNodeStyleSetMaxWidthPercent, nullptr);
    apply_dimension(
        yg, s.min_height, YGNodeStyleSetMinHeight, YGNodeStyleSetMinHeightPercent, nullptr);
    Dimension eff_max_h = s.max_height;
    if (node.tag == Tag::Input) {
      if (const auto* ix = get_extra<InputExtra>(node); ix && ix->props.max_height.has_value()) {
        if (eff_max_h.unit == Dimension::Unit::Points) {
          eff_max_h.value = std::min(eff_max_h.value, *ix->props.max_height);
        } else if (eff_max_h.unit == Dimension::Unit::Undefined ||
                   eff_max_h.unit == Dimension::Unit::Auto) {
          eff_max_h = Dimension::points(*ix->props.max_height);
        }
      }
    }
    apply_dimension(
        yg, eff_max_h, YGNodeStyleSetMaxHeight, YGNodeStyleSetMaxHeightPercent, nullptr);

    // Block-style <Scroll maxHeight={N}> should hug its content up to N instead of
    // collapsing to 0 (Yoga sees a Scroll as a leaf because its content container is
    // laid out detached). Core::commit() resolves the actual height from content.
    const bool wants_intrinsic_scroll =
        node.tag == Tag::Scroll && s.height.unit == Dimension::Unit::Undefined &&
        s.max_height.unit == Dimension::Unit::Points;
    if (wants_intrinsic_scroll != node.intrinsic_scroll) {
      node.intrinsic_scroll = wants_intrinsic_scroll;
      if (wants_intrinsic_scroll) intrinsic_scrolls_.push_back(node.id);
    }

    apply_edges(yg, s.margin, YGNodeStyleSetMargin);
  }

  auto set_border = [&](YGEdge edge, Points w) {
    YGNodeStyleSetBorder(yg, edge, w > 0.0f ? w : YGUndefined);
  };
  set_border(YGEdgeTop, s.view.border_widths.top);
  set_border(YGEdgeRight, s.view.border_widths.right);
  set_border(YGEdgeBottom, s.view.border_widths.bottom);
  set_border(YGEdgeLeft, s.view.border_widths.left);

  YGNodeRef container = (node.content_yg_node != nullptr) ? node.content_yg_node : yg;
  YGNodeStyleSetFlexDirection(container, to_yg(s.flex_direction));
  YGNodeStyleSetJustifyContent(container, to_yg(s.justify_content));
  YGNodeStyleSetAlignItems(container, to_yg(s.align_items));
  YGNodeStyleSetFlexWrap(container, to_yg(s.flex_wrap));

  YGNodeStyleSetGap(container, YGGutterAll, s.gap.value_or(YGUndefined));
  if (s.row_gap.has_value()) {
    YGNodeStyleSetGap(container, YGGutterRow, *s.row_gap);
  }
  if (s.column_gap.has_value()) {
    YGNodeStyleSetGap(container, YGGutterColumn, *s.column_gap);
  }
  if (node.tag == Tag::Input) {
    apply_edges(container, resolve_input_padding(node), YGNodeStyleSetPadding);
  } else {
    apply_edges(container, s.padding, YGNodeStyleSetPadding);
  }

  if (node.content_yg_node != nullptr) {
    apply_edges(yg, Edges{}, YGNodeStyleSetPadding);
    if (node.tag == Tag::Scroll) {
      bool horizontal = false;
      if (const auto* sx = get_extra<ScrollExtra>(node)) {
        horizontal = sx->config.horizontal;
      }
      if (horizontal) {
        YGNodeStyleSetFlexDirection(
            node.content_yg_node,
            s.flex_direction == FlexDirection::Column ? YGFlexDirectionRow : to_yg(s.flex_direction));
      }
    }
  }
}

void Core::collect_text_spans(NodeId id,
                              NodeId owner_element,
                              const TextStyle& inherited,
                              NodeId& last_span_owner,
                              std::vector<TextSpan>& out) const {
  const Node* node = get_node(id);
  if (!node) return;

  if (node->kind == NodeKind::TextFragment) {
    if (!node->text_content.empty()) {
      if (!out.empty() && last_span_owner == owner_element && out.back().style == inherited) {
        out.back().text += node->text_content;
      } else {
        out.push_back(TextSpan{node->text_content, inherited, owner_element});
        last_span_owner = owner_element;
      }
    }
    return;
  }

  TextStyle current = inherited;
  if (node->style.color.has_value()) current.color = *node->style.color;
  if (node->style.inline_background_color.has_value()) {
    current.background_color = *node->style.inline_background_color;
  }
  if (node->style.explicit_mask & kExplicitBorderRadii) {
    current.bg_radius = node->style.view.border_radii.top_left;
  }
  if (node->style.padding.left.has_value()) {
    current.bg_padding_x = *node->style.padding.left;
  }
  if (node->style.font_size.has_value()) current.font_size = *node->style.font_size;
  if (node->style.font_weight.has_value()) current.font_weight = *node->style.font_weight;
  if (node->style.font_style.has_value()) current.font_style = *node->style.font_style;
  if (node->style.font_variant.has_value()) current.font_variant = *node->style.font_variant;
  if (node->style.text_decoration_line.has_value()) {
    current.text_decoration_line = *node->style.text_decoration_line;
  }
  if (node->style.letter_spacing.has_value()) current.letter_spacing = *node->style.letter_spacing;
  if (node->style.line_height.has_value()) current.line_height = *node->style.line_height;
  if (node->style.text_align.has_value()) current.text_align = *node->style.text_align;
  if (node->style.font_family.has_value()) current.font_family = *node->style.font_family;

  for (NodeId child_id : node->children) {
    collect_text_spans(child_id, id, current, last_span_owner, out);
  }
}

void Core::rebuild_root_text(Node& root_text) {
  auto& tx = ensure_extra<TextExtra>(root_text);
  bool prev_interactive_spans = tx.has_interactive_spans;
  bool prev_hover_spans = tx.has_hover_spans;
  tx.has_interactive_spans = false;
  tx.has_hover_spans = false;
  AttributedText attr;
  TextStyle base;
  if (root_text.style.color.has_value()) base.color = *root_text.style.color;
  if (root_text.style.font_size.has_value()) base.font_size = *root_text.style.font_size;
  if (root_text.style.font_weight.has_value()) base.font_weight = *root_text.style.font_weight;
  if (root_text.style.font_style.has_value()) base.font_style = *root_text.style.font_style;
  if (root_text.style.font_variant.has_value()) base.font_variant = *root_text.style.font_variant;
  if (root_text.style.text_decoration_line.has_value()) {
    base.text_decoration_line = *root_text.style.text_decoration_line;
  }
  if (root_text.style.letter_spacing.has_value()) base.letter_spacing = *root_text.style.letter_spacing;
  if (root_text.style.line_height.has_value()) base.line_height = *root_text.style.line_height;
  if (root_text.style.text_align.has_value()) base.text_align = *root_text.style.text_align;
  if (root_text.style.font_family.has_value()) base.font_family = *root_text.style.font_family;

  attr.align = base.text_align;
  attr.number_of_lines = tx.props.number_of_lines;
  attr.ellipsize_mode = tx.props.ellipsize_mode;
  NodeId last_span_owner = kInvalidNodeId;
  for (NodeId child_id : root_text.children) {
    collect_text_spans(child_id, root_text.id, base, last_span_owner, attr.spans);
  }
  for (const auto& sp : attr.spans) {
    if (sp.owner_element != root_text.id && sp.owner_element != kInvalidNodeId) {
      if (const Node* owner = get_node(sp.owner_element)) {
        if (owner->event_mask.has(EventMask::kPress)) tx.has_interactive_spans = true;
        if (node_wants_hover(sp.owner_element)) tx.has_hover_spans = true;
        if (tx.has_interactive_spans && tx.has_hover_spans) break;
      }
    }
  }
  if (prev_interactive_spans != tx.has_interactive_spans ||
      prev_hover_spans != tx.has_hover_spans) {
    root_text.event_mask_dirty = true;
  }

  bool metrics_same = tx.cached_attributed_text.metrics_equal(attr);
  tx.cached_attributed_text = std::move(attr);
  root_text.text_dirty = false;
  if (!metrics_same) {
    root_text.text_layout_dirty = true;
  } else {
    root_text.text_color_dirty = true;
  }
}

void Core::apply(std::span<const Op> ops) {
  for (const auto& op : ops) {
    apply_op(op);
  }
}

void Core::apply_op(const Op& op) {
  if (const auto* create = std::get_if<OpCreateElement>(&op)) {
    Node& node = ensure_slot(create->id);
    node.id = create->id;
    node.kind = NodeKind::Element;
    node.tag = create->tag;
    node.is_native_view = true;
    node.mounted = false;
    has_unmounted_nodes_ = true;
    if (create->tag == Tag::Text) {
      ensure_extra<TextExtra>(node);
      node.text_dirty = true;
      node.text_layout_dirty = true;
      mark_dirty_text(node.id);
    } else if (create->tag == Tag::Scroll) {
      ensure_extra<ScrollExtra>(node);
      node.extra_dirty = true;
    } else if (create->tag == Tag::Input) {
      ensure_extra<InputExtra>(node);
      node.extra_dirty = true;
    } else if (create->tag == Tag::Image) {
      ensure_extra<ImageExtra>(node);
    } else if (create->tag == Tag::Icon) {
      ensure_extra<IconExtra>(node);
    } else if (create->tag == Tag::Overlay) {
      ensure_extra<OverlayExtra>(node);
      node.extra_dirty = true;
    } else if (create->tag == Tag::Window) {
      ensure_extra<WindowExtra>(node);
      node.extra_dirty = true;
    } else if (create->tag == Tag::Native) {
      ensure_extra<NativeExtra>(node);
    } else if (create->tag == Tag::Selectable) {
      ensure_extra<SelectableExtra>(node);
      ++selectable_container_count_;
    }
    attach_yoga_node(node);
    layout_dirty_ = true;
    mark_dirty_node(node.id);
    return;
  }

  if (const auto* create_text = std::get_if<OpCreateText>(&op)) {
    Node& node = ensure_slot(create_text->id);
    node.id = create_text->id;
    node.kind = NodeKind::TextFragment;
    node.text_content = create_text->text;
    node.is_native_view = false;
    return;
  }

  if (const auto* tmpl_op = std::get_if<OpCreateTemplate>(&op)) {
    if (!tmpl_op->tmpl || tmpl_op->tmpl->nodes.empty()) return;
    const auto& defs = tmpl_op->tmpl->nodes;
    auto id_at = [&](size_t idx) -> NodeId {
      if (!tmpl_op->ids.empty()) return tmpl_op->ids[idx];
      return tmpl_op->base_id + static_cast<NodeId>(idx);
    };

    // Pre-size slots_ once to avoid repeated reallocations.
    NodeId max_id = 0;
    for (size_t i = 0; i < defs.size(); ++i) {
      max_id = std::max(max_id, id_at(i));
    }
    if (max_id >= slots_.size()) {
      slots_.resize(static_cast<size_t>(max_id) + 1);
    }

    for (size_t i = 0; i < defs.size(); ++i) {
      const auto& def = defs[i];
      NodeId nid = id_at(i);
      Node& node = ensure_slot(nid);
      node.id = nid;

      if (def.is_text_fragment) {
        node.kind = NodeKind::TextFragment;
        node.text_content = def.text;
        node.is_native_view = false;
      } else {
        node.kind = NodeKind::Element;
        node.tag = def.tag;
        if (def.has_style) {
          node.style = def.style;
          if (node.style.view != ViewStyle{}) node.style_dirty = true;
        }
        bool inside_txt = (def.parent_index >= 0) &&
                          is_inside_text(id_at(static_cast<size_t>(def.parent_index)));
        if (inside_txt) {
          node.is_native_view = false;
        } else {
          node.is_native_view = true;
          node.mounted = false;
          has_unmounted_nodes_ = true;
          if (def.tag == Tag::Text) {
            ensure_extra<TextExtra>(node);
            node.text_dirty = true;
            node.text_layout_dirty = true;
            mark_dirty_text(nid);
          } else if (def.tag == Tag::Selectable) {
            ensure_extra<SelectableExtra>(node);
            ++selectable_container_count_;
          }
          // Attach Yoga node directly; skip sync_yoga_style when node has default style
          if (node.yg_node == nullptr) {
            node.yg_node = YGNodeNewWithConfig(yg_config_);
            if (node.tag == Tag::Text) {
              YGNodeSetContext(node.yg_node, reinterpret_cast<void*>(static_cast<uintptr_t>(node.id)));
              YGNodeSetMeasureFunc(
                  node.yg_node,
                  [](const YGNode* yg_node,
                     float width,
                     YGMeasureMode width_mode,
                     float height,
                     YGMeasureMode height_mode) -> YGSize {
                    float out_w = 0.0f;
                    float out_h = 0.0f;
                    Core::measure_text_node(yg_node,
                                            width,
                                            static_cast<int>(width_mode),
                                            height,
                                            static_cast<int>(height_mode),
                                            out_w,
                                            out_h);
                    return YGSize{out_w, out_h};
                  });
            }
            if (def.has_style) {
              sync_yoga_style(node);
            }
          }
        }
      }

      if (def.parent_index >= 0) {
        NodeId pid = id_at(static_cast<size_t>(def.parent_index));
        Node* parent = get_node(pid);
        if (parent) {
          parent->children.push_back(nid);
          node.parent = pid;
          if (!is_inside_text(pid)) {
            if (YGNode* container = child_yoga_container(*parent); container && node.yg_node) {
              YGNodeInsertChild(container, node.yg_node, YGNodeGetChildCount(container));
              parent->children_dirty = true;
            }
          } else {
            mark_enclosing_text_dirty(pid, false);
          }
        }
      }
    }
    mark_subtree_dirty(id_at(0));
    layout_dirty_ = true;
    return;
  }

  if (const auto* set_style = std::get_if<OpSetStyle>(&op)) {
    Node* node = get_node(set_style->id);
    if (!node) return;
    if (node->interaction) {
      auto& ix = *node->interaction;
      if (ix.base_style == set_style->style) return;
      ix.base_style = set_style->style;
      recompute_interactive_style(*node);
      return;
    }
    apply_effective_style(*node, set_style->style);
    return;
  }

  if (const auto* ss = std::get_if<OpSetStateStyles>(&op)) {
    Node* node = get_node(ss->id);
    if (!node || node->kind != NodeKind::Element) return;
    bool had_interaction = node->interaction != nullptr;
    auto& ix = ensure_interaction(*node);
    if (!had_interaction) {
      ix.base_style = node->style;
      if (focused_node_ != kInvalidNodeId) {
        bool is_self = (focused_node_ == node->id);
        ix.focused = is_self && !ix.disabled;
        ix.focus_visible = ix.focused && (keyboard_focus_modality_ || node->tag == Tag::Input);
        ix.focus_within = (is_self || is_node_descendant_of(focused_node_, node->id));
      }
    }
    if (ix.state_styles == ss->styles) return;
    ix.state_styles = ss->styles;
    recompute_interactive_style(*node);
    if (node->is_native_view) {
      node->event_mask_dirty = true;
      mark_dirty_node(node->id);
    } else if (node->tag == Tag::Text) {
      mark_enclosing_text_dirty(node->id, /*color_only=*/true);
    }
    return;
  }

  if (const auto* dis = std::get_if<OpSetDisabled>(&op)) {
    set_node_disabled(dis->id, dis->disabled);
    return;
  }

  if (const auto* sm = std::get_if<OpShowMenu>(&op)) {
    if (sm->options) pending_menu_ops_.push_back(MountShowMenu{sm->menu_id, sm->options});
    return;
  }

  if (const auto* cm = std::get_if<OpCloseMenu>(&op)) {
    pending_menu_ops_.push_back(MountCloseMenu{cm->menu_id});
    return;
  }

  if (const auto* set_text = std::get_if<OpSetText>(&op)) {
    Node* node = get_node(set_text->id);
    if (!node || node->kind != NodeKind::TextFragment) return;
    if (node->text_content == set_text->text) return;
    node->text_content = set_text->text;
    mark_enclosing_text_dirty(node->id, /*color_only=*/false);
    return;
  }

  if (const auto* tp = std::get_if<OpSetTextProps>(&op)) {
    Node* node = get_node(tp->id);
    if (!node || node->tag != Tag::Text) return;
    auto& tx = ensure_extra<TextExtra>(*node);
    if (tx.props == tp->props) return;
    bool layout_changed = (tx.props.number_of_lines != tp->props.number_of_lines) ||
                          (tx.props.ellipsize_mode != tp->props.ellipsize_mode);
    bool selectable_changed = (tx.props.selectable != tp->props.selectable);
    bool color_changed = (tx.props.selection_color != tp->props.selection_color);
    tx.props = tp->props;
    if (layout_changed) {
      mark_enclosing_text_dirty(node->id, /*color_only=*/false);
    } else if (selectable_changed) {
      node->extra_dirty = true;
      mark_dirty_node(node->id);
    }
    if (selectable_changed && !is_text_node_selectable(*node)) {
      invalidate_selection_for_node(node->id);
    } else if (color_changed && selection_.scope_root != kInvalidNodeId) {
      recompute_selection_visuals();
    }
    return;
  }

  if (const auto* sp = std::get_if<OpSetSelectableProps>(&op)) {
    Node* node = get_node(sp->id);
    if (!node || node->tag != Tag::Selectable) return;
    auto& sx = ensure_extra<SelectableExtra>(*node);
    if (sx.props == sp->props) return;
    bool enabled_changed = (sx.props.enabled != sp->props.enabled);
    bool color_changed = (sx.props.selection_color != sp->props.selection_color);
    sx.props = sp->props;
    if (enabled_changed) {
      mark_descendant_texts_extra_dirty(node->id);
      if (!sx.props.enabled) {
        invalidate_selection_for_node(node->id);
      }
    } else if (color_changed && selection_.scope_root == node->id) {
      recompute_selection_visuals();
    }
    return;
  }

  if (const auto* set_mask = std::get_if<OpSetEventMask>(&op)) {
    Node* node = get_node(set_mask->id);
    if (!node) return;
    if (node->event_mask == set_mask->mask) return;
    node->event_mask = set_mask->mask;
    node->event_mask_dirty = true;
    mark_dirty_node(node->id);
    return;
  }

  if (const auto* sc = std::get_if<OpSetScrollConfig>(&op)) {
    Node* node = get_node(sc->id);
    if (!node || node->tag != Tag::Scroll) return;
    auto& sx = ensure_extra<ScrollExtra>(*node);
    if (sx.config == sc->config) return;
    sx.config = sc->config;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    sync_yoga_style(*node);
    layout_dirty_ = true;
    return;
  }

  if (const auto* ip = std::get_if<OpSetInputProps>(&op)) {
    Node* node = get_node(ip->id);
    if (!node || node->tag != Tag::Input) return;
    auto& ix = ensure_extra<InputExtra>(*node);
    InputProps merged = ip->props;
    if (node->style.color.has_value()) merged.color = *node->style.color;
    if (node->style.font_size.has_value()) merged.font_size = *node->style.font_size;
    if (node->style.font_weight.has_value()) merged.font_weight = *node->style.font_weight;
    if (node->style.font_style.has_value()) merged.font_style = *node->style.font_style;
    if (node->style.letter_spacing.has_value()) merged.letter_spacing = *node->style.letter_spacing;
    if (node->style.line_height.has_value()) merged.line_height = *node->style.line_height;
    if (node->style.text_align.has_value()) merged.text_align = *node->style.text_align;
    if (node->style.font_family.has_value()) merged.font_family = *node->style.font_family;
    merged.padding = node->style.padding;

    bool external_text_changed = ix.editor.sync_external_value(merged.value);
    if (ix.props == merged && !external_text_changed) return;

    bool max_h_changed = (ix.props.max_height != merged.max_height);
    bool auto_grow_changed = (ix.props.auto_grow != merged.auto_grow);
    bool size_changed =
        (ix.props.font_size != merged.font_size || ix.props.padding != merged.padding ||
         ix.props.multiline != merged.multiline || max_h_changed || auto_grow_changed ||
         ix.props.line_height != merged.line_height || ix.props.font_style != merged.font_style ||
         ix.props.font_weight != merged.font_weight ||
         ix.props.letter_spacing != merged.letter_spacing ||
         ix.props.font_family != merged.font_family ||
         (merged.multiline && merged.auto_grow &&
          (external_text_changed || ix.props.placeholder != merged.placeholder)));
    bool highlights_changed = (ix.props.highlights != merged.highlights);
    bool text_or_metrics_changed =
        size_changed || external_text_changed || highlights_changed ||
        ix.props.placeholder != merged.placeholder ||
        ix.props.secure_text_entry != merged.secure_text_entry ||
        ix.props.text_align != merged.text_align;
    bool input_color_changed =
        (ix.props.color != merged.color) || (ix.props.placeholder_color != merged.placeholder_color);

    ix.props = std::move(merged);
    if (text_or_metrics_changed) {
      ix.layout_dirty = true;
      ix.color_dirty = false;
    } else if (input_color_changed) {
      ix.color_dirty = true;
    }
    ix.render_dirty = true;
    if (external_text_changed) {
      ix.scroll_to_caret = true;
    }
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    if (max_h_changed && node->yg_node) {
      sync_yoga_style(*node);
    }
    if (size_changed) {
      if (node->yg_node) YGNodeMarkDirty(node->yg_node);
      layout_dirty_ = true;
    }
    return;
  }

  if (const auto* img = std::get_if<OpSetImageProps>(&op)) {
    Node* node = get_node(img->id);
    if (!node || node->tag != Tag::Image) return;
    auto& gx = ensure_extra<ImageExtra>(*node);
    gx.prop_tint_color = img->props.tint_color;
    ImageProps merged = img->props;
    if (!merged.tint_color.has_value() && node->style.color.has_value()) {
      merged.tint_color = node->style.color;
    }
    if (gx.props == merged) return;
    gx.props = std::move(merged);
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    return;
  }

  if (const auto* ic = std::get_if<OpSetIconProps>(&op)) {
    Node* node = get_node(ic->id);
    if (!node || node->tag != Tag::Icon) return;
    auto& ix = ensure_extra<IconExtra>(*node);
    ix.prop_tint_color = ic->props.tint_color;
    IconProps merged = ic->props;
    if (!merged.tint_color.has_value() && node->style.color.has_value()) {
      merged.tint_color = node->style.color;
    }
    if (ix.props == merged) return;
    bool size_changed = (ix.props.size != merged.size);
    ix.props = std::move(merged);
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    if (size_changed && node->yg_node) {
      sync_yoga_style(*node);
      layout_dirty_ = true;
      mark_subtree_dirty(node->id);
    }
    return;
  }

  if (const auto* ov = std::get_if<OpSetOverlayProps>(&op)) {
    Node* node = get_node(ov->id);
    if (!node || node->tag != Tag::Overlay) return;
    auto& ox = ensure_extra<OverlayExtra>(*node);
    if (ox.props == ov->props) return;
    bool geom_changed =
        ox.props.modal != ov->props.modal || ox.props.anchor != ov->props.anchor ||
        ox.props.placement != ov->props.placement || ox.props.offset != ov->props.offset ||
        ox.props.viewport_margin != ov->props.viewport_margin;
    ox.props = ov->props;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    if (geom_changed) {
      layout_dirty_ = true;
    }
    return;
  }

  if (const auto* win = std::get_if<OpSetWindowProps>(&op)) {
    Node* node = get_node(win->id);
    if (!node || node->tag != Tag::Window) return;
    auto& wx = ensure_extra<WindowExtra>(*node);
    if (wx.props == win->props) return;
    wx.props = win->props;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    sync_yoga_style(*node);
    layout_dirty_ = true;
    return;
  }

  if (const auto* nat = std::get_if<OpSetNativeProps>(&op)) {
    Node* node = get_node(nat->id);
    if (!node || node->tag != Tag::Native) return;
    auto& nx = ensure_extra<NativeExtra>(*node);
    if (nx.props == nat->props) return;
    nx.props = nat->props;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    return;
  }

  if (const auto* ins = std::get_if<OpInsertChild>(&op)) {
    Node* parent = get_node(ins->parent);
    Node* child = get_node(ins->child);
    if (!parent || !child) return;

    if (child->parent != kInvalidNodeId) {
      if (Node* old_parent = get_node(child->parent)) {
        std::erase(old_parent->children, child->id);
        YGNode* old_container = child_yoga_container(*old_parent);
        if (old_container && child->yg_node) {
          YGNodeRemoveChild(old_container, child->yg_node);
        }
        old_parent->children_dirty = true;
        mark_dirty_node(old_parent->id);
        if (old_parent->tag == Tag::Text || is_inside_text(old_parent->id)) {
          mark_enclosing_text_dirty(old_parent->id, false);
        }
        if (child->mounted && old_parent->mounted) {
          pending_removals_.push_back(PendingRemoval{old_parent->id, child->id});
          std::erase(old_parent->mounted_children, child->id);
        }
      }
    }

    size_t insert_idx = parent->children.size();
    if (ins->before != kInvalidNodeId) {
      auto it = std::find(parent->children.begin(), parent->children.end(), ins->before);
      if (it != parent->children.end()) {
        insert_idx = static_cast<size_t>(std::distance(parent->children.begin(), it));
      }
    }
    parent->children.insert(parent->children.begin() + static_cast<ptrdiff_t>(insert_idx),
                            child->id);
    child->parent = parent->id;

    if (is_inside_text(parent->id)) {
      if (child->is_native_view) {
        child->is_native_view = false;
        detach_yoga_node(*child);
      }
      mark_enclosing_text_dirty(parent->id, false);
    } else if (YGNode* container = child_yoga_container(*parent); container && child->yg_node) {
      size_t yg_idx = 0;
      if (insert_idx + 1 == parent->children.size()) {
        // Fast O(1) append path (avoids O(N^2) scan on containers with thousands of children!)
        yg_idx = YGNodeGetChildCount(container);
      } else {
        for (size_t i = 0; i < insert_idx; ++i) {
          if (const Node* sib = get_node(parent->children[i]); sib && sib->yg_node) {
            ++yg_idx;
          }
        }
      }
      YGNodeInsertChild(container, child->yg_node, yg_idx);
      parent->children_dirty = true;
      mark_dirty_node(parent->id);
      if (!child->mounted) has_unmounted_nodes_ = true;
      mark_subtree_dirty(child->id);
      layout_dirty_ = true;
    }
    return;
  }

  if (const auto* rem = std::get_if<OpRemoveChild>(&op)) {
    Node* parent = get_node(rem->parent);
    Node* child = get_node(rem->child);
    if (!parent || !child) return;
    if (child->parent != parent->id) return;

    std::erase(parent->children, child->id);
    child->parent = kInvalidNodeId;

    if (YGNode* container = child_yoga_container(*parent); container && child->yg_node) {
      YGNodeRemoveChild(container, child->yg_node);
      layout_dirty_ = true;
    }
    if (parent->tag == Tag::Text || is_inside_text(parent->id)) {
      mark_enclosing_text_dirty(parent->id, false);
    }
    if (child->mounted && parent->mounted) {
      pending_removals_.push_back(PendingRemoval{parent->id, child->id});
      std::erase(parent->mounted_children, child->id);
    }
    parent->children_dirty = true;
    mark_dirty_node(parent->id);
    invalidate_selection_for_node(child->id);
    return;
  }

  if (const auto* destroy = std::get_if<OpDestroyNode>(&op)) {
    Node* node = get_node(destroy->id);
    if (!node || destroy->id == kRootNodeId) return;
    invalidate_selection_for_node(node->id);

    if (node->parent != kInvalidNodeId) {
      if (Node* parent = get_node(node->parent)) {
        std::erase(parent->children, node->id);
        if (YGNode* container = child_yoga_container(*parent); container && node->yg_node) {
          YGNodeRemoveChild(container, node->yg_node);
          layout_dirty_ = true;
        }
        if (parent->tag == Tag::Text || is_inside_text(parent->id)) {
          mark_enclosing_text_dirty(parent->id, false);
        }
        if (node->mounted && parent->mounted) {
          pending_removals_.push_back(PendingRemoval{parent->id, node->id});
          std::erase(parent->mounted_children, node->id);
        }
        parent->children_dirty = true;
        mark_dirty_node(parent->id);
      }
    }

    if (node->kind == NodeKind::Element && node->tag == Tag::Selectable &&
        selectable_container_count_ > 0) {
      --selectable_container_count_;
    }
    if (node->mounted && node->is_native_view) {
      pending_destroys_.push_back(node->id);
    }
    if (focused_node_ == node->id) {
      set_focused_node(kInvalidNodeId);
    }
    detach_yoga_node(*node);
    slots_[destroy->id].reset();
    return;
  }

  if (const auto* title = std::get_if<OpSetWindowTitle>(&op)) {
    pending_window_title_ = title->title;
    return;
  }

  if (const auto* so = std::get_if<OpSetSlotOffset>(&op)) {
    Node* node = get_node(so->id);
    if (!node) return;
    if (node->has_slot_offset && std::fabs(node->slot_top - so->top) <= 0.01f &&
        std::fabs(node->slot_height - so->height) <= 0.01f) {
      return;
    }
    node->has_slot_offset = true;
    node->slot_top = so->top;
    node->slot_height = so->height;
    if (node->yg_node) {
      YGNodeStyleSetPositionType(node->yg_node, YGPositionTypeAbsolute);
      YGNodeStyleSetPosition(node->yg_node, YGEdgeTop, node->slot_top);
      YGNodeStyleSetPosition(node->yg_node, YGEdgeLeft, 0.0f);
      YGNodeStyleSetPosition(node->yg_node, YGEdgeRight, 0.0f);
      if (node->slot_height > 0.0f) {
        YGNodeStyleSetHeight(node->yg_node, node->slot_height);
      }
      layout_dirty_ = true;
      mark_subtree_dirty(node->id);
    }
    return;
  }

  if (const auto* anim = std::get_if<OpAnimation>(&op)) {
    pending_anim_ops_.push_back(anim->anim);
    return;
  }

  if (const auto* cap = std::get_if<OpSetPointerCapture>(&op)) {
    pending_pointer_captures_.push_back(*cap);
    return;
  }
  if (const auto* sc_off = std::get_if<OpSetScrollOffset>(&op)) {
    if (Node* node = get_node(sc_off->id); node && node->tag == Tag::Scroll) {
      auto& sx = ensure_extra<ScrollExtra>(*node);
      sx.last_scroll_offset = sc_off->offset;
      sx.has_last_scroll_offset = true;
    }
    for (auto& existing : pending_scroll_offsets_) {
      if (existing.id == sc_off->id) {
        existing.offset = sc_off->offset;
        existing.animated = sc_off->animated;
        return;
      }
    }
    pending_scroll_offsets_.push_back(*sc_off);
    return;
  }

  if (const auto* foc = std::get_if<OpSetFocus>(&op)) {
    pending_focus_ = foc->id;
    set_focused_node(foc->id);
    return;
  }

  if (const auto* tt = std::get_if<OpSetTooltip>(&op)) {
    Node* node = get_node(tt->id);
    if (!node || node->kind != NodeKind::Element) return;
    if (!node->interaction && !tt->tooltip.has_value()) return;
    bool had_interaction = node->interaction != nullptr;
    auto& ix = ensure_interaction(*node);
    if (!had_interaction) {
      ix.base_style = node->style;
    }
    if (ix.tooltip == tt->tooltip) return;
    ix.tooltip = tt->tooltip;
    ix.tooltip_dirty = true;
    if (node->is_native_view) {
      mark_dirty_node(node->id);
    }
    return;
  }

  if (const auto* la = std::get_if<OpSetLayoutAnimation>(&op)) {
    Node* node = get_node(la->id);
    if (!node || node->kind != NodeKind::Element) return;
    if (!node->interaction && !la->config.active()) return;
    bool had_interaction = node->interaction != nullptr;
    auto& ix = ensure_interaction(*node);
    if (!had_interaction) {
      ix.base_style = node->style;
    }
    if (ix.layout_animation == la->config) return;
    ix.layout_animation = la->config;
    ix.layout_animation_dirty = true;
    if (node->is_native_view) {
      mark_dirty_node(node->id);
    }
    return;
  }
}

void Core::apply_effective_style(Node& node, const Style& next) {
  if (node.style == next) return;

  const Style& prev = node.style;
  bool layout_changed = !prev.layout_equals(next);
  bool visual_changed = !(prev.view == next.view);
  bool z_changed = (prev.z_index != next.z_index);
  bool text_metric_changed = !prev.text_metrics_equal(next);
  bool is_inline_text =
      (node.kind == NodeKind::Element && node.tag == Tag::Text && !node.is_native_view);
  bool color_changed = (prev.color != next.color);
  bool text_visual_changed =
      color_changed ||
      (prev.text_decoration_line != next.text_decoration_line) ||
      (is_inline_text && (prev.inline_background_color != next.inline_background_color ||
                          prev.view.border_radii != next.view.border_radii ||
                          prev.padding.left != next.padding.left));

  node.style = next;

  if (visual_changed && node.is_native_view) {
    node.style_dirty = true;
    mark_dirty_node(node.id);
  }

  if (z_changed && node.parent != kInvalidNodeId) {
    if (Node* p = get_node(node.parent)) {
      p->children_dirty = true;
      mark_dirty_node(p->id);
    }
  }

  if (node.tag == Tag::Input) {
    auto& ix = ensure_extra<InputExtra>(node);
    ix.props.color = node.style.color.value_or(Color::black());
    if (node.style.font_size.has_value()) ix.props.font_size = *node.style.font_size;
    if (node.style.font_weight.has_value()) ix.props.font_weight = *node.style.font_weight;
    if (node.style.font_style.has_value()) ix.props.font_style = *node.style.font_style;
    if (node.style.letter_spacing.has_value()) ix.props.letter_spacing = *node.style.letter_spacing;
    if (node.style.line_height.has_value()) ix.props.line_height = *node.style.line_height;
    if (node.style.text_align.has_value()) ix.props.text_align = *node.style.text_align;
    if (node.style.font_family.has_value()) ix.props.font_family = *node.style.font_family;
    ix.props.padding = node.style.padding;

    if (layout_changed || text_metric_changed) {
      ix.layout_dirty = true;
      ix.color_dirty = false;
      ix.render_dirty = true;
      node.extra_dirty = true;
      mark_dirty_node(node.id);
      if (node.yg_node) YGNodeMarkDirty(node.yg_node);
      layout_dirty_ = true;
    } else if (color_changed) {
      // Color-only update: recolor existing PreparedText without Yoga layout or Pango re-shaping.
      ix.color_dirty = true;
      ix.render_dirty = true;
      node.extra_dirty = true;
      mark_dirty_node(node.id);
    }
  }

  if (node.tag == Tag::Image && color_changed) {
    auto& gx = ensure_extra<ImageExtra>(node);
    std::optional<Color> eff_tint =
        gx.prop_tint_color.has_value() ? gx.prop_tint_color : node.style.color;
    if (gx.props.tint_color != eff_tint) {
      gx.props.tint_color = eff_tint;
      node.extra_dirty = true;
      mark_dirty_node(node.id);
    }
  } else if (node.tag == Tag::Icon && color_changed) {
    auto& ic = ensure_extra<IconExtra>(node);
    std::optional<Color> eff_tint =
        ic.prop_tint_color.has_value() ? ic.prop_tint_color : node.style.color;
    if (ic.props.tint_color != eff_tint) {
      ic.props.tint_color = eff_tint;
      node.extra_dirty = true;
      mark_dirty_node(node.id);
    }
  }

  if (layout_changed && node.yg_node) {
    sync_yoga_style(node);
    layout_dirty_ = true;
    mark_subtree_dirty(node.id);
  }

  if (node.kind == NodeKind::Element && node.tag == Tag::Text) {
    if (text_metric_changed) {
      mark_enclosing_text_dirty(node.id, /*color_only=*/false);
    } else if (text_visual_changed) {
      mark_enclosing_text_dirty(node.id, /*color_only=*/true);
    }
  }
}

void Core::recompute_interactive_style(Node& node) {
  auto* ix = node.interaction.get();
  if (!ix) return;
  if (!ix->state_styles) {
    apply_effective_style(node, ix->base_style);
    return;
  }
  const auto& ss = *ix->state_styles;

  Style eff = ix->base_style;
  // Precedence: disabled > active (pressed) > focusVisible > focus > focusWithin > hover > base.
  if (!ix->disabled) {
    if (ix->hovered && ss.has_hover) eff = eff.merged_with(ss.hover);
    if (ix->focus_within && ss.has_focus_within) eff = eff.merged_with(ss.focus_within);
    if (ix->focused && ss.has_focus) eff = eff.merged_with(ss.focus);
    if (ix->focus_visible && ss.has_focus_visible) eff = eff.merged_with(ss.focus_visible);
    if (ix->pressed && ss.has_active) eff = eff.merged_with(ss.active);
  } else if (ss.has_disabled) {
    eff = eff.merged_with(ss.disabled);
  }
  apply_effective_style(node, eff);
}

void Core::set_node_hovered(NodeId id, bool hovered) {
  Node* node = get_node(id);
  if (!node || node->kind != NodeKind::Element || !node->interaction) return;
  auto& ix = *node->interaction;
  if (!ix.state_styles || ix.hovered == hovered) return;
  ix.hovered = hovered;
  recompute_interactive_style(*node);
}

void Core::set_node_pressed(NodeId id, bool pressed) {
  Node* node = get_node(id);
  if (!node || node->kind != NodeKind::Element || !node->interaction) return;
  auto& ix = *node->interaction;
  if (!ix.state_styles || ix.pressed == pressed) return;
  if (pressed && ix.disabled) return;
  ix.pressed = pressed;
  recompute_interactive_style(*node);
}

void Core::set_node_disabled(NodeId id, bool disabled) {
  Node* node = get_node(id);
  if (!node || node->kind != NodeKind::Element) return;
  bool had_interaction = node->interaction != nullptr;
  auto& ix = ensure_interaction(*node);
  if (!had_interaction) {
    ix.base_style = node->style;
  }
  if (ix.disabled == disabled) return;
  ix.disabled = disabled;
  if (disabled) ix.pressed = false;
  recompute_interactive_style(*node);
  if (node->is_native_view) {
    node->event_mask_dirty = true;
    mark_dirty_node(id);
  } else if (node->tag == Tag::Text) {
    mark_enclosing_text_dirty(id, /*color_only=*/true);
  }
}

bool Core::is_node_disabled(NodeId id) const noexcept {
  const Node* node = get_node(id);
  return node && node->interaction && node->interaction->disabled;
}

bool Core::node_wants_hover(NodeId id) const noexcept {
  const Node* node = get_node(id);
  return node && node->interaction && node->interaction->state_styles &&
         node->interaction->state_styles->has_hover && !node->interaction->disabled;
}

bool Core::node_wants_active(NodeId id) const noexcept {
  const Node* node = get_node(id);
  return node && node->interaction && node->interaction->state_styles &&
         node->interaction->state_styles->has_active && !node->interaction->disabled;
}

void Core::layout_detached_subtrees_recursive(NodeId id, Size active_viewport) {
  Node* node = get_node(id);
  if (!node || !node->is_native_view) return;
  bool yg_dirty = node->yg_node && YGNodeGetHasNewLayout(node->yg_node);
  if (!node->subtree_dirty && !yg_dirty) return;

  Size child_viewport = active_viewport;

  if (node->tag == Tag::Scroll && node->yg_node && node->content_yg_node) {
    float vw = YGNodeLayoutGetWidth(node->yg_node);
    float vh = YGNodeLayoutGetHeight(node->yg_node);
    bool horizontal = false;
    if (const auto* sx = get_extra<ScrollExtra>(*node)) {
      horizontal = sx->config.horizontal;
    }
    if (horizontal) {
      YGNodeStyleSetWidth(node->content_yg_node, YGUndefined);
      YGNodeStyleSetHeight(node->content_yg_node, vh);
      YGNodeCalculateLayout(node->content_yg_node, YGUndefined, vh, YGDirectionLTR);
    } else {
      YGNodeStyleSetWidth(node->content_yg_node, vw);
      YGNodeStyleSetHeight(node->content_yg_node, YGUndefined);
      YGNodeCalculateLayout(node->content_yg_node, vw, YGUndefined, YGDirectionLTR);
    }
  } else if (node->tag == Tag::Overlay && node->content_yg_node) {
    if (auto* ox = get_extra<OverlayExtra>(*node);
        ox && ox->props.anchor != kInvalidNodeId && !ox->props.modal) {
      position_anchored_popover(*node, active_viewport);
    } else {
      YGNodeStyleSetWidth(node->content_yg_node, active_viewport.width);
      YGNodeStyleSetHeight(node->content_yg_node, active_viewport.height);
      YGNodeStyleSetMaxWidth(node->content_yg_node, YGUndefined);
      YGNodeStyleSetMaxHeight(node->content_yg_node, YGUndefined);
      YGNodeCalculateLayout(
          node->content_yg_node, active_viewport.width, active_viewport.height, YGDirectionLTR);
    }
  } else if (node->tag == Tag::Window && node->content_yg_node) {
    Size win_sz = active_viewport;
    if (const auto* wx = get_extra<WindowExtra>(*node)) {
      if (!wx->props.is_primary) {
        win_sz = wx->runtime_size.value_or(Size{wx->props.width, wx->props.height});
      }
    }
    child_viewport = win_sz;
    YGNodeStyleSetWidth(node->content_yg_node, win_sz.width);
    YGNodeStyleSetHeight(node->content_yg_node, win_sz.height);
    YGNodeCalculateLayout(node->content_yg_node, win_sz.width, win_sz.height, YGDirectionLTR);
  }

  for (NodeId child_id : node->children) {
    layout_detached_subtrees_recursive(child_id, child_viewport);
  }
}

void Core::position_anchored_popover(Node& node, Size active_viewport) {
  auto* ox = get_extra<OverlayExtra>(node);
  if (!ox || ox->props.anchor == kInvalidNodeId || !node.content_yg_node) return;
  const Node* anchor = get_node(ox->props.anchor);
  if (!anchor) return;
  auto anchor_origin = node_viewport_origin(ox->props.anchor);
  if (!anchor_origin.has_value()) return;

  const Bounds ab{anchor_origin->x,
                  anchor_origin->y,
                  anchor->yg_node ? YGNodeLayoutGetWidth(anchor->yg_node) : anchor->last_frame.width,
                  anchor->yg_node ? YGNodeLayoutGetHeight(anchor->yg_node) : anchor->last_frame.height};

  const float margin = std::max(0.0f, ox->props.viewport_margin);
  const float vw = active_viewport.width;
  const float vh = active_viewport.height;
  const float max_avail_w = std::max(1.0f, vw - 2.0f * margin);
  const float max_avail_h = std::max(1.0f, vh - 2.0f * margin);

  // Measure the popover's own Yoga container (preserving its padding, borders, gap, and width/maxWidth).
  YGNodeRef content = node.content_yg_node;
  const Style& s = node.style;
  auto set_border = [&](YGEdge edge, float w) {
    YGNodeStyleSetBorder(content, edge, w > 0.0f ? w : YGUndefined);
  };
  set_border(YGEdgeTop, s.view.border_widths.top);
  set_border(YGEdgeRight, s.view.border_widths.right);
  set_border(YGEdgeBottom, s.view.border_widths.bottom);
  set_border(YGEdgeLeft, s.view.border_widths.left);

  if (s.width.unit == Dimension::Unit::Points) {
    YGNodeStyleSetWidth(content, s.width.value);
  } else if (s.width.unit == Dimension::Unit::Percent) {
    YGNodeStyleSetWidth(content, s.width.value * 0.01f * vw);
  } else {
    YGNodeStyleSetWidthAuto(content);
  }
  if (s.height.unit == Dimension::Unit::Points) {
    YGNodeStyleSetHeight(content, s.height.value);
  } else if (s.height.unit == Dimension::Unit::Percent) {
    YGNodeStyleSetHeight(content, s.height.value * 0.01f * vh);
  } else {
    YGNodeStyleSetHeightAuto(content);
  }

  float max_w = max_avail_w;
  if (s.max_width.unit == Dimension::Unit::Points) {
    max_w = std::min(max_w, s.max_width.value);
  } else if (s.max_width.unit == Dimension::Unit::Percent) {
    max_w = std::min(max_w, s.max_width.value * 0.01f * vw);
  }
  float max_h = max_avail_h;
  if (s.max_height.unit == Dimension::Unit::Points) {
    max_h = std::min(max_h, s.max_height.value);
  } else if (s.max_height.unit == Dimension::Unit::Percent) {
    max_h = std::min(max_h, s.max_height.value * 0.01f * vh);
  }
  YGNodeStyleSetMaxWidth(content, max_w);
  YGNodeStyleSetMaxHeight(content, max_h);
  if (s.min_width.unit == Dimension::Unit::Points) {
    YGNodeStyleSetMinWidth(content, s.min_width.value);
  } else {
    YGNodeStyleSetMinWidth(content, YGUndefined);
  }
  if (s.min_height.unit == Dimension::Unit::Points) {
    YGNodeStyleSetMinHeight(content, s.min_height.value);
  } else {
    YGNodeStyleSetMinHeight(content, YGUndefined);
  }

  YGNodeCalculateLayout(content, YGUndefined, YGUndefined, YGDirectionLTR);

  const float pw = YGNodeLayoutGetWidth(content);
  const float ph = YGNodeLayoutGetHeight(content);
  if (!std::isfinite(pw) || !std::isfinite(ph) || pw <= 0.0f || ph <= 0.0f) {
    ox->popover_frame = Bounds{};
    return;
  }

  const float off = ox->props.offset;
  const auto place = ox->props.placement;

  auto align_axis = [](PopoverPlacement p, float a0, float a1, float size) -> float {
    switch (p) {
      case PopoverPlacement::BottomStart:
      case PopoverPlacement::TopStart:
      case PopoverPlacement::LeftStart:
      case PopoverPlacement::RightStart:
        return a0;
      case PopoverPlacement::BottomEnd:
      case PopoverPlacement::TopEnd:
      case PopoverPlacement::LeftEnd:
      case PopoverPlacement::RightEnd:
        return a1 - size;
      default:
        return a0 + (a1 - a0 - size) * 0.5f;
    }
  };

  float px = 0.0f;
  float py = 0.0f;
  if (place <= PopoverPlacement::TopEnd) {
    px = align_axis(place, ab.x, ab.x + ab.width, pw);
    float below = ab.y + ab.height + off;
    float above = ab.y - off - ph;
    bool bottom_pref = (place <= PopoverPlacement::BottomEnd);
    py = bottom_pref ? below : above;
    if (bottom_pref && py + ph > vh - margin && above >= margin) {
      py = above;
    } else if (!bottom_pref && py < margin && below + ph <= vh - margin) {
      py = below;
    }
  } else {
    py = align_axis(place, ab.y, ab.y + ab.height, ph);
    float right = ab.x + ab.width + off;
    float left = ab.x - off - pw;
    bool right_pref = (place <= PopoverPlacement::RightEnd);
    px = right_pref ? right : left;
    if (right_pref && px + pw > vw - margin && left >= margin) {
      px = left;
    } else if (!right_pref && px < margin && right + pw <= vw - margin) {
      px = right;
    }
  }

  px = std::clamp(px, margin, std::max(margin, vw - margin - pw));
  py = std::clamp(py, margin, std::max(margin, vh - margin - ph));
  ox->popover_frame = Bounds{px, py, pw, ph};
}

void Core::emit_node_updates(Node& node, bool check_frame, MountBatch& batch) {
  // 1. Create view if not yet mounted
  if (!node.mounted) {
    batch.items.push_back(MountCreateView{node.id, to_view_kind(node.tag)});
    node.mounted = true;
    if (node.style.view != ViewStyle{}) {
      node.style_dirty = true;
    }
    if (!node.event_mask.empty()) {
      node.event_mask_dirty = true;
    }
    if (node.interaction && node.interaction->tooltip.has_value()) {
      node.interaction->tooltip_dirty = true;
    }
    if (node.interaction && node.interaction->layout_animation.active()) {
      node.interaction->layout_animation_dirty = true;
    }
    if (node.tag == Tag::Scroll || node.tag == Tag::Input || node.tag == Tag::Overlay ||
        node.tag == Tag::Window) {
      node.extra_dirty = true;
    } else if (node.tag == Tag::Image) {
      if (const auto* gx = get_extra<ImageExtra>(node); gx && !gx->props.source.empty()) {
        node.extra_dirty = true;
      }
    } else if (node.tag == Tag::Icon) {
      if (const auto* ix = get_extra<IconExtra>(node); ix && !ix->props.source.empty()) {
        node.extra_dirty = true;
      }
    } else if (node.tag == Tag::Native) {
      if (const auto* nx = get_extra<NativeExtra>(node); nx && !nx->props.component.empty()) {
        node.extra_dirty = true;
      }
    }
    check_frame = true;
  }

  // 2. Style diff
  if (node.style_dirty) {
    node.style_dirty = false;
    if (node.style.view != node.last_view_style) {
      node.last_view_style = node.style.view;
      batch.items.push_back(MountSetViewStyle{node.id, node.style.view});
    }
  }

  // 3. Event mask diff
  if (node.event_mask_dirty) {
    node.event_mask_dirty = false;
    EventMask eff_mask = node.event_mask;
    if (node_wants_hover(node.id)) eff_mask.set(EventMask::kNativeHover, true);
    if (node_wants_active(node.id)) eff_mask.set(EventMask::kNativeActive, true);
    if (node.tag == Tag::Text) {
      if (const auto* tx = get_extra<TextExtra>(node)) {
        if (tx->has_interactive_spans) eff_mask.set(EventMask::kSpanPress, true);
        if (tx->has_hover_spans) eff_mask.set(EventMask::kSpanHover, true);
      }
    }
    if (eff_mask != node.last_event_mask) {
      node.last_event_mask = eff_mask;
      batch.items.push_back(MountSetEventMask{node.id, eff_mask});
    }
  }

  if (node.interaction && node.interaction->tooltip_dirty) {
    node.interaction->tooltip_dirty = false;
    if (node.interaction->tooltip != node.interaction->last_emitted_tooltip) {
      node.interaction->last_emitted_tooltip = node.interaction->tooltip;
      batch.items.push_back(MountSetTooltip{node.id, node.interaction->tooltip});
    }
  }

  if (node.interaction && node.interaction->layout_animation_dirty) {
    node.interaction->layout_animation_dirty = false;
    if (node.interaction->layout_animation != node.interaction->last_emitted_layout_animation) {
      node.interaction->last_emitted_layout_animation = node.interaction->layout_animation;
      batch.items.push_back(MountSetLayoutAnimation{node.id, node.interaction->layout_animation});
    }
  }

  // 4. Frame diff (only when layout changed or newly mounted)
  bool width_changed = false;
  if (check_frame && node.yg_node && node.id != kRootNodeId) {
    Bounds frame;
    if (node.tag == Tag::Overlay && node.content_yg_node) {
      const auto* ox = get_extra<OverlayExtra>(node);
      if (ox && ox->props.anchor != kInvalidNodeId && !ox->props.modal) {
        frame = ox->popover_frame;
      } else {
        frame = Bounds{
            0.0f,
            0.0f,
            YGNodeLayoutGetWidth(node.content_yg_node),
            YGNodeLayoutGetHeight(node.content_yg_node),
        };
      }
    } else if (node.tag == Tag::Window && node.content_yg_node) {
      frame = Bounds{
          0.0f,
          0.0f,
          YGNodeLayoutGetWidth(node.content_yg_node),
          YGNodeLayoutGetHeight(node.content_yg_node),
      };
    } else {
      frame = Bounds{
          YGNodeLayoutGetLeft(node.yg_node),
          YGNodeLayoutGetTop(node.yg_node),
          YGNodeLayoutGetWidth(node.yg_node),
          YGNodeLayoutGetHeight(node.yg_node),
      };
    }
    if (!node.has_last_frame || !node.last_frame.approx_equal(frame)) {
      width_changed = !node.has_last_frame || std::fabs(node.last_frame.width - frame.width) > 0.01f;
      node.last_frame = frame;
      node.has_last_frame = true;
      batch.items.push_back(MountSetFrame{node.id, frame});
    }
  }

  // 5. Element-specific diffs
  if (node.tag == Tag::Scroll) {
    auto& sx = ensure_extra<ScrollExtra>(node);
    if (node.extra_dirty) {
      node.extra_dirty = false;
      if (sx.config != sx.last_config || !sx.has_last_content_size) {
        sx.last_config = sx.config;
        batch.items.push_back(MountSetScrollConfig{node.id, sx.config});
      }
    }
    if (check_frame && node.content_yg_node) {
      Size content_sz{
          YGNodeLayoutGetWidth(node.content_yg_node),
          YGNodeLayoutGetHeight(node.content_yg_node),
      };
      if (!sx.has_last_content_size ||
          std::fabs(sx.last_content_size.width - content_sz.width) > 0.01f ||
          std::fabs(sx.last_content_size.height - content_sz.height) > 0.01f) {
        sx.last_content_size = content_sz;
        sx.has_last_content_size = true;
        batch.items.push_back(MountSetScrollContentSize{node.id, content_sz});
      }
    }
  } else if (node.tag == Tag::Input) {
    auto& ix = ensure_extra<InputExtra>(node);
    if (node.extra_dirty) {
      node.extra_dirty = false;
      if (!ix.has_last_props || ix.props != ix.last_props) {
        ix.last_props = ix.props;
        ix.has_last_props = true;
        batch.items.push_back(MountSetInputProps{node.id, ix.props});
      }
    }
    Bounds cur_frame = node.has_last_frame ? node.last_frame : Bounds{};
    bool frame_changed = check_frame || width_changed;
    if (ix.layout_dirty || !ix.prepared_text || (ix.props.multiline && width_changed)) {
      refresh_input_layout(node, cur_frame, /*force_layout=*/true);
      ix.color_dirty = false;
      ix.render_dirty = true;
    } else if (ix.color_dirty) {
      ix.color_dirty = false;
      if (text_engine_ && ix.prepared_text) {
        bool showing_placeholder = false;
        AttributedText display_attr = ix.editor.build_display_text(ix.props, showing_placeholder);
        auto recolored = text_engine_->recolor(ix.prepared_text, display_attr);
        if (recolored) {
          ix.prepared_text = std::move(recolored);
        }
      }
      ix.render_dirty = true;
    } else if (frame_changed) {
      Size inner = resolve_input_inner_size(node, cur_frame);
      ix.editor.clamp_scroll(ix.props.multiline, ix.content_size, inner);
      ix.render_dirty = true;
    }
    if (ix.scroll_to_caret) {
      ix.scroll_to_caret = false;
      Size inner = resolve_input_inner_size(node, cur_frame);
      Points fallback_lh = ix.props.line_height.value_or(std::ceil(ix.props.font_size * 1.4f));
      uint32_t disp_caret =
          ix.editor.logical_to_display_byte(ix.editor.caret(), ix.props, /*include_preedit_cursor=*/true);
      Bounds cr = (ix.prepared_text && (!ix.editor.text().empty() || !ix.editor.preedit().empty()))
                      ? ix.prepared_text->caret_rect(
                            disp_caret, fallback_lh, ix.editor.caret_affinity_upstream())
                      : Bounds{0.0f, 0.0f, 2.0f, fallback_lh};
      ix.editor.ensure_caret_visible(ix.props.multiline, cr, ix.content_size, inner);
      ix.render_dirty = true;
    }
    if (ix.render_dirty || !ix.has_last_render_state) {
      ix.render_dirty = false;
      InputRenderState st = build_input_render_state(node, ix, cur_frame);
      if (!ix.has_last_render_state || !(ix.last_render_state == st)) {
        ix.last_render_state = st;
        ix.has_last_render_state = true;
        batch.items.push_back(MountSetInputState{node.id, std::move(st)});
      }
    }
    if (ix.props.has_on_selection_change) {
      auto sel = ix.editor.selection_utf16();
      if (!ix.has_reported_selection || ix.last_reported_selection != sel) {
        ix.has_reported_selection = true;
        ix.last_reported_selection = sel;
        pending_input_selection_events_.push_back(
            InputSelectionChangeEvent{node.id, sel.first, sel.second});
      }
    }
  } else if (node.tag == Tag::Image) {
    if (node.extra_dirty) {
      node.extra_dirty = false;
      auto& gx = ensure_extra<ImageExtra>(node);
      if (!gx.has_last_props || gx.props != gx.last_props) {
        gx.last_props = gx.props;
        gx.has_last_props = true;
        batch.items.push_back(MountSetImageProps{node.id, gx.props});
      }
    }
  } else if (node.tag == Tag::Icon) {
    if (node.extra_dirty) {
      node.extra_dirty = false;
      auto& ix = ensure_extra<IconExtra>(node);
      if (!ix.has_last_props || ix.props != ix.last_props) {
        ix.last_props = ix.props;
        ix.has_last_props = true;
        batch.items.push_back(MountSetIconProps{node.id, ix.props});
      }
    }
  } else if (node.tag == Tag::Native) {
    if (node.extra_dirty) {
      node.extra_dirty = false;
      auto& nx = ensure_extra<NativeExtra>(node);
      if (!nx.has_last_props || nx.props != nx.last_props) {
        nx.last_props = nx.props;
        nx.has_last_props = true;
        batch.items.push_back(MountSetNativeProps{node.id, nx.props});
      }
    }
  } else if (node.tag == Tag::Overlay) {
    if (node.extra_dirty) {
      node.extra_dirty = false;
      auto& ox = ensure_extra<OverlayExtra>(node);
      if (!ox.has_last_props || ox.props != ox.last_props) {
        ox.last_props = ox.props;
        ox.has_last_props = true;
        batch.items.push_back(MountSetOverlayProps{node.id, ox.props});
      }
    }
  } else if (node.tag == Tag::Window) {
    if (node.extra_dirty) {
      node.extra_dirty = false;
      auto& wx = ensure_extra<WindowExtra>(node);
      if (!wx.has_last_props || wx.props != wx.last_props) {
        wx.last_props = wx.props;
        wx.has_last_props = true;
        batch.items.push_back(MountSetWindowProps{node.id, wx.props});
      }
    }
  } else if (node.tag == Tag::Text) {
    auto& tx = ensure_extra<TextExtra>(node);
    bool eff_selectable = is_text_node_selectable(node);
    if ((!tx.has_emitted_selectable && eff_selectable) ||
        (tx.has_emitted_selectable && tx.last_emitted_selectable != eff_selectable)) {
      tx.has_emitted_selectable = true;
      tx.last_emitted_selectable = eff_selectable;
      batch.items.push_back(MountSetTextSelectable{node.id, eff_selectable});
    }
    node.extra_dirty = false;

    if (node.text_dirty) {
      rebuild_root_text(node);
    }
    Points w = node.yg_node ? YGNodeLayoutGetWidth(node.yg_node) : 0.0f;
    Points h = node.yg_node ? YGNodeLayoutGetHeight(node.yg_node) : 0.0f;

    bool needs_geometry = eff_selectable || tx.has_interactive_spans || tx.has_hover_spans;
    bool needs_full_layout =
        node.text_layout_dirty || !tx.last_prepared_text ||
        (needs_geometry && !tx.last_prepared_text->has_selection_geometry) ||
        (width_changed && std::fabs(w - tx.last_prepared_text->wrap_width) > 0.01f);

    if (needs_full_layout) {
      node.text_layout_dirty = false;
      node.text_color_dirty = false;
      auto prepared = text_engine_->layout(tx.cached_attributed_text, w, h, needs_geometry);
      if (!tx.last_prepared_text || !(*tx.last_prepared_text == *prepared)) {
        tx.last_prepared_text = prepared;
        batch.items.push_back(MountSetTextLayout{node.id, std::move(prepared)});
        if (selection_.active_visuals.contains(node.id)) {
          recompute_selection_visuals();
        }
      }
    } else if (node.text_color_dirty) {
      node.text_color_dirty = false;
      // Fast path: recolor existing shaped runs without Pango re-shaping!
      auto recolored = text_engine_->recolor(tx.last_prepared_text, tx.cached_attributed_text);
      if (recolored && !(*tx.last_prepared_text == *recolored)) {
        tx.last_prepared_text = recolored;
        batch.items.push_back(MountSetTextLayout{node.id, std::move(recolored)});
      }
    }
  }
}

void Core::reconcile_children(Node& node, MountBatch& batch) {
  if (!node.children_dirty) return;
  node.children_dirty = false;

  std::vector<NodeId> desired;
  desired.reserve(node.children.size());
  bool has_nonzero_z = false;
  for (NodeId child_id : node.children) {
    const Node* child = get_node(child_id);
    if (!child || !child->is_native_view) continue;
    if (child->style.z_index != 0) has_nonzero_z = true;
    desired.push_back(child_id);
  }

  if (has_nonzero_z && desired.size() > 1) {
    std::stable_sort(desired.begin(), desired.end(), [this](NodeId a, NodeId b) {
      const Node* na = get_node(a);
      const Node* nb = get_node(b);
      int32_t za = na ? na->style.z_index : 0;
      int32_t zb = nb ? nb->style.z_index : 0;
      return za < zb;
    });
  }

  if (node.mounted_children == desired) return;

  // Fast O(N) initial-mount path (avoids O(N^2) cur.find/insert on large containers)
  if (node.mounted_children.empty()) {
    for (uint32_t i = 0; i < desired.size(); ++i) {
      batch.items.push_back(MountInsertView{node.id, desired[i], i});
    }
    node.mounted_children = std::move(desired);
    return;
  }

  for (NodeId old_id : node.mounted_children) {
    if (std::find(desired.begin(), desired.end(), old_id) == desired.end()) {
      batch.items.push_back(MountRemoveView{node.id, old_id});
    }
  }

  std::vector<NodeId> cur;
  cur.reserve(node.mounted_children.size());
  for (NodeId old_id : node.mounted_children) {
    if (std::find(desired.begin(), desired.end(), old_id) != desired.end()) {
      cur.push_back(old_id);
    }
  }

  for (uint32_t i = 0; i < desired.size(); ++i) {
    NodeId target = desired[i];
    if (i < cur.size() && cur[i] == target) {
      continue;
    }
    auto it = std::find(cur.begin(), cur.end(), target);
    if (it != cur.end()) {
      cur.erase(it);
    }
    cur.insert(cur.begin() + static_cast<ptrdiff_t>(i), target);
    batch.items.push_back(MountInsertView{node.id, target, i});
  }
  node.mounted_children = std::move(desired);
}

void Core::sync_mount_recursive(NodeId id, bool parent_layout_changed, MountBatch& batch) {
  Node* node = get_node(id);
  if (!node || !node->is_native_view) return;

  bool yg_new_layout = node->yg_node && YGNodeGetHasNewLayout(node->yg_node);
  bool content_new_layout = node->content_yg_node && YGNodeGetHasNewLayout(node->content_yg_node);
  bool check_frame = !node->mounted || yg_new_layout || content_new_layout || parent_layout_changed;

  if (!check_frame && !node->subtree_dirty) {
    return;
  }

  if (yg_new_layout) YGNodeSetHasNewLayout(node->yg_node, false);
  if (content_new_layout) YGNodeSetHasNewLayout(node->content_yg_node, false);

  bool was_mounted = node->mounted;
  emit_node_updates(*node, check_frame, batch);
  node->subtree_dirty = false;
  node->in_dirty_nodes = false;

  if (node->tag == Tag::Input || node->tag == Tag::Image || node->tag == Tag::Icon ||
      node->tag == Tag::Native || node->tag == Tag::Text) {
    return;
  }

  bool child_layout_hint = !was_mounted || content_new_layout;
  for (NodeId child_id : node->children) {
    Node* child = get_node(child_id);
    if (!child || !child->is_native_view) continue;
    sync_mount_recursive(child_id, child_layout_hint, batch);
  }

  reconcile_children(*node, batch);
}

MountBatch Core::commit() {
  MountBatch batch;
  batch.commit_id = ++commit_counter_;

  if (pending_window_title_.has_value()) {
    batch.items.push_back(MountSetWindowTitle{std::move(*pending_window_title_)});
    pending_window_title_.reset();
  }

  for (const auto& rem : pending_removals_) {
    batch.items.push_back(MountRemoveView{rem.parent, rem.child});
  }
  pending_removals_.clear();

  for (NodeId id : pending_destroys_) {
    batch.items.push_back(MountDestroyView{id});
  }
  pending_destroys_.clear();

  // Only rebuild dirty text nodes (O(dirty_texts), not O(slots_)!)
  for (NodeId tid : dirty_texts_) {
    if (Node* n = get_node(tid)) {
      n->in_dirty_texts = false;
      if (n->is_native_view && n->tag == Tag::Text && n->text_dirty) {
        bool was_layout_dirty = n->text_layout_dirty;
        rebuild_root_text(*n);
        if (n->text_layout_dirty || was_layout_dirty) {
          if (n->yg_node) YGNodeMarkDirty(n->yg_node);
          layout_dirty_ = true;
        }
      }
    }
  }
  dirty_texts_.clear();

  bool did_layout = false;
  if (layout_dirty_) {
    if (Node* root = get_node(kRootNodeId); root && root->yg_node) {
      // Resolve intrinsic <Scroll maxHeight> heights: lay out, read content height,
      // clamp to maxHeight, apply as the scroll's explicit height, repeat if shifted.
      constexpr int kMaxIntrinsicScrollPasses = 3;
      for (int pass = 0; pass < kMaxIntrinsicScrollPasses; ++pass) {
        YGNodeCalculateLayout(root->yg_node, viewport_.width, viewport_.height, YGDirectionLTR);
        if (has_detached_roots_) {
          layout_detached_subtrees_recursive(kRootNodeId, viewport_);
        }
        if (intrinsic_scrolls_.empty()) break;
        bool adjusted = false;
        for (NodeId sid : intrinsic_scrolls_) {
          Node* n = get_node(sid);
          if (!n || !n->intrinsic_scroll || !n->yg_node || !n->content_yg_node) continue;
          if (const auto* sx = get_extra<ScrollExtra>(*n); sx && sx->config.horizontal) continue;
          const Dimension max_h = n->style.max_height;
          if (max_h.unit != Dimension::Unit::Points) continue;
          const Points content_h = YGNodeLayoutGetHeight(n->content_yg_node);
          const Points target = std::min(content_h, max_h.value);
          if (std::fabs(YGNodeLayoutGetHeight(n->yg_node) - target) > 0.5f) {
            YGNodeStyleSetHeight(n->yg_node, target);
            n->subtree_dirty = true;  // re-measure content against the settled width
            adjusted = true;
          }
        }
        if (!adjusted) break;
      }
      if (!intrinsic_scrolls_.empty()) {
        std::erase_if(intrinsic_scrolls_, [this](NodeId id) {
          const Node* n = get_node(id);
          return !n || !n->intrinsic_scroll;
        });
      }
    }
    layout_dirty_ = false;
    did_layout = true;
  }

  if (did_layout || has_unmounted_nodes_) {
    if (has_unmounted_nodes_ && slots_.size() > 64) {
      batch.items.reserve(slots_.size() * 2);
    }
    has_unmounted_nodes_ = false;
    sync_mount_recursive(kRootNodeId, false, batch);
    // Clear any remaining flags on detached/orphan dirty nodes
    for (NodeId id : dirty_nodes_) {
      if (Node* n = get_node(id)) {
        n->in_dirty_nodes = false;
      }
    }
    dirty_nodes_.clear();
  } else if (!dirty_nodes_.empty()) {
    // O(changed) fast path: ZERO tree walk, ZERO Yoga layout!
    for (NodeId id : dirty_nodes_) {
      Node* n = get_node(id);
      if (!n) continue;
      n->in_dirty_nodes = false;
      n->subtree_dirty = false;
      if (!n->is_native_view || !n->mounted) continue;
      emit_node_updates(*n, /*check_frame=*/false, batch);
      reconcile_children(*n, batch);
    }
    dirty_nodes_.clear();
  }

  for (auto& aop : pending_anim_ops_) {
    batch.items.push_back(MountAnimOp{std::move(aop)});
  }
  pending_anim_ops_.clear();

  for (const auto& cap : pending_pointer_captures_) {
    batch.items.push_back(MountSetPointerCapture{cap.id, cap.pointer_id, cap.captured});
  }
  pending_pointer_captures_.clear();

  for (const auto& sc_off : pending_scroll_offsets_) {
    batch.items.push_back(MountSetScrollOffset{sc_off.id, sc_off.offset, sc_off.animated});
  }
  pending_scroll_offsets_.clear();

  if (pending_focus_.has_value()) {
    batch.items.push_back(MountSetFocus{*pending_focus_});
    pending_focus_.reset();
  }

  for (auto& sel : pending_selection_updates_) {
    batch.items.push_back(std::move(sel));
  }
  pending_selection_updates_.clear();

  for (auto& m : pending_menu_ops_) {
    batch.items.push_back(std::move(m));
  }
  pending_menu_ops_.clear();

  return batch;
}

std::optional<SelectionChangeEvent> Core::take_pending_selection_event() {
  if (!pending_selection_event_.has_value()) return std::nullopt;
  auto ev = std::move(*pending_selection_event_);
  pending_selection_event_.reset();
  return ev;
}

std::vector<InputSelectionChangeEvent> Core::take_pending_input_selection_events() {
  std::vector<InputSelectionChangeEvent> out;
  out.swap(pending_input_selection_events_);
  return out;
}

std::optional<std::pair<uint32_t, uint32_t>> Core::input_selection(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return std::nullopt;
  const auto* ix = get_extra<InputExtra>(*node);
  if (!ix) return std::pair<uint32_t, uint32_t>{0, 0};
  return ix->editor.selection_utf16();
}

bool Core::set_input_selection(NodeId id,
                               uint32_t start_utf16,
                               uint32_t end_utf16,
                               const InputProps* override_props) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return false;
  auto& ix = ensure_extra<InputExtra>(*node);
  if (override_props && ix.editor.sync_external_value(override_props->value)) {
    ix.props.value = ix.editor.text();
    ix.layout_dirty = true;
    ix.render_dirty = true;
  }
  if (!ix.editor.set_selection_utf16(start_utf16, end_utf16)) return false;
  ix.render_dirty = true;
  ix.scroll_to_caret = true;
  mark_dirty_node(node->id);
  return true;
}

InputEditResult Core::insert_input_text(NodeId id,
                                        std::string_view text,
                                        std::optional<uint32_t> replace_start_utf16,
                                        std::optional<uint32_t> replace_end_utf16,
                                        const InputProps* override_props) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return {};
  auto& ix = ensure_extra<InputExtra>(*node);
  if (override_props) {
    if (ix.editor.sync_external_value(override_props->value)) {
      ix.props.value = ix.editor.text();
    }
    ix.props.editable = override_props->editable;
    ix.props.multiline = override_props->multiline;
  }
  InputEditResult res =
      ix.editor.insert_text_at(text, ix.props, replace_start_utf16, replace_end_utf16);
  if (res.text_changed) {
    ix.props.value = ix.editor.text();
    ix.layout_dirty = true;
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    if (ix.props.multiline && ix.props.auto_grow) {
      if (node->yg_node) YGNodeMarkDirty(node->yg_node);
      layout_dirty_ = true;
    }
  } else if (res.visual_changed) {
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    mark_dirty_node(node->id);
  }
  return res;
}

bool Core::is_text_node_selectable(const Node& node) const noexcept {
  if (node.kind != NodeKind::Element || node.tag != Tag::Text || !node.is_native_view) {
    return false;
  }
  if (const auto* tx = get_extra<TextExtra>(node)) {
    if (tx->props.selectable.has_value()) {
      return *tx->props.selectable;
    }
  }
  if (selectable_container_count_ == 0) {
    return false;
  }
  NodeId cur = node.parent;
  for (int depth = 0; depth < 512 && cur != kInvalidNodeId; ++depth) {
    const Node* anc = get_node(cur);
    if (!anc) break;
    if (anc->tag == Tag::Selectable) {
      const auto* sx = get_extra<SelectableExtra>(*anc);
      return sx ? sx->props.enabled : true;
    }
    if (anc->tag == Tag::Overlay || anc->tag == Tag::Window) break;
    cur = anc->parent;
  }
  return false;
}

bool Core::is_node_descendant_of(NodeId id, NodeId ancestor) const noexcept {
  if (id == kInvalidNodeId || ancestor == kInvalidNodeId) return false;
  NodeId cur = id;
  for (int depth = 0; depth < 512 && cur != kInvalidNodeId; ++depth) {
    if (cur == ancestor) return true;
    const Node* n = get_node(cur);
    if (!n) break;
    cur = n->parent;
  }
  return false;
}

void Core::mark_descendant_texts_extra_dirty(NodeId root_id) {
  const Node* root = get_node(root_id);
  if (!root) return;
  for (NodeId cid : root->children) {
    Node* child = get_node(cid);
    if (!child || !child->is_native_view) continue;
    if (child->tag == Tag::Overlay || child->tag == Tag::Window) continue;
    if (child->tag == Tag::Text) {
      child->extra_dirty = true;
      mark_dirty_node(cid);
    } else {
      mark_descendant_texts_extra_dirty(cid);
    }
  }
}

NodeId Core::find_selection_scope(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node) return kInvalidNodeId;

  if (node->kind == NodeKind::Element && node->tag == Tag::Text && node->is_native_view) {
    if (const auto* tx = get_extra<TextExtra>(*node);
        tx && tx->props.selectable.has_value() && !(*tx->props.selectable)) {
      return kInvalidNodeId;
    }
  }

  NodeId cur = id;
  for (int depth = 0; depth < 512 && cur != kInvalidNodeId; ++depth) {
    const Node* anc = get_node(cur);
    if (!anc) break;
    if (anc->tag == Tag::Selectable) {
      const auto* sx = get_extra<SelectableExtra>(*anc);
      if (!sx || sx->props.enabled) {
        return anc->id;
      }
      return kInvalidNodeId;
    }
    if (anc->tag == Tag::Overlay || anc->tag == Tag::Window) break;
    cur = anc->parent;
  }

  if (node->kind == NodeKind::Element && node->tag == Tag::Text && node->is_native_view) {
    if (is_text_node_selectable(*node)) {
      return node->id;
    }
  }
  return kInvalidNodeId;
}

void Core::collect_scope_text_nodes(NodeId scope_root, std::vector<NodeId>& out) const {
  const Node* root = get_node(scope_root);
  if (!root) return;
  if (root->kind == NodeKind::Element && root->tag == Tag::Text && root->is_native_view) {
    if (is_text_node_selectable(*root)) {
      out.push_back(scope_root);
    }
    return;
  }
  for (NodeId cid : root->children) {
    const Node* child = get_node(cid);
    if (!child || !child->is_native_view) continue;
    if (child->tag == Tag::Overlay || child->tag == Tag::Window) continue;
    collect_scope_text_nodes(cid, out);
  }
}

Color Core::effective_selection_color(NodeId text_id, NodeId scope_root) const noexcept {
  if (const Node* tn = get_node(text_id)) {
    if (const auto* tx = get_extra<TextExtra>(*tn); tx && tx->props.selection_color.has_value()) {
      return *tx->props.selection_color;
    }
  }
  if (const Node* sn = get_node(scope_root); sn && sn->tag == Tag::Selectable) {
    if (const auto* sx = get_extra<SelectableExtra>(*sn);
        sx && sx->props.selection_color.has_value()) {
      return *sx->props.selection_color;
    }
  }
  return kDefaultSelectionColor;
}

std::optional<Core::SelectionPoint> Core::hit_test_scope(NodeId scope_root,
                                                         Point vp_pt,
                                                         Point scroll_shift,
                                                         bool char_box) const {
  std::vector<NodeId> texts;
  collect_scope_text_nodes(scope_root, texts);
  if (texts.empty()) return std::nullopt;

  struct Candidate {
    NodeId id = kInvalidNodeId;
    Bounds vp_bounds;
    std::shared_ptr<const PreparedText> prepared;
  };
  std::vector<Candidate> cands;
  cands.reserve(texts.size());
  for (NodeId tid : texts) {
    const Node* tn = get_node(tid);
    if (!tn) continue;
    const auto* tx = get_extra<TextExtra>(*tn);
    if (!tx || !tx->last_prepared_text) continue;
    auto orig = node_viewport_origin(tid);
    if (!orig.has_value()) continue;
    Bounds f = tn->has_last_frame ? tn->last_frame : Bounds{};
    Bounds vb{orig->x + scroll_shift.x, orig->y + scroll_shift.y, f.width, f.height};
    cands.push_back(Candidate{tid, vb, tx->last_prepared_text});
  }
  if (cands.empty()) return std::nullopt;

  auto hit_cand = [&](const Candidate& c) -> SelectionPoint {
    Points lx = vp_pt.x - c.vp_bounds.x;
    Points ly = vp_pt.y - c.vp_bounds.y;
    uint32_t off = char_box ? c.prepared->hit_test_char(lx, ly) : c.prepared->hit_test(lx, ly);
    return SelectionPoint{c.id, off};
  };

  if (cands.size() == 1) {
    return hit_cand(cands[0]);
  }

  // 1. Direct bounding-box hit
  for (const auto& c : cands) {
    if (vp_pt.x >= c.vp_bounds.x && vp_pt.x <= c.vp_bounds.x + c.vp_bounds.width &&
        vp_pt.y >= c.vp_bounds.y && vp_pt.y <= c.vp_bounds.y + c.vp_bounds.height) {
      return hit_cand(c);
    }
  }

  // 2. Vertically aligned with one or more blocks (pick horizontally closest)
  const Candidate* best_row = nullptr;
  float best_dx = std::numeric_limits<float>::infinity();
  for (const auto& c : cands) {
    if (vp_pt.y >= c.vp_bounds.y && vp_pt.y <= c.vp_bounds.y + c.vp_bounds.height) {
      float dx = 0.0f;
      if (vp_pt.x < c.vp_bounds.x) dx = c.vp_bounds.x - vp_pt.x;
      else if (vp_pt.x > c.vp_bounds.x + c.vp_bounds.width) {
        dx = vp_pt.x - (c.vp_bounds.x + c.vp_bounds.width);
      }
      if (dx < best_dx) {
        best_dx = dx;
        best_row = &c;
      }
    }
  }
  if (best_row) {
    return hit_cand(*best_row);
  }

  // 3. Above all blocks / below all blocks / in vertical gap
  float min_top = cands.front().vp_bounds.y;
  float max_bottom = cands.front().vp_bounds.y + cands.front().vp_bounds.height;
  for (const auto& c : cands) {
    min_top = std::min(min_top, c.vp_bounds.y);
    max_bottom = std::max(max_bottom, c.vp_bounds.y + c.vp_bounds.height);
  }
  if (vp_pt.y < min_top) {
    return SelectionPoint{cands.front().id, 0};
  }
  if (vp_pt.y >= max_bottom) {
    return SelectionPoint{cands.back().id, cands.back().prepared->text_byte_len};
  }

  const Candidate* nearest = &cands.front();
  float best_dy = std::numeric_limits<float>::infinity();
  for (const auto& c : cands) {
    float cy = c.vp_bounds.y + c.vp_bounds.height * 0.5f;
    float dy = std::fabs(vp_pt.y - cy);
    if (dy < best_dy) {
      best_dy = dy;
      nearest = &c;
    }
  }
  return hit_cand(*nearest);
}

void Core::queue_selection_update(NodeId id, std::vector<Bounds> rects, Color color) {
  for (auto& existing : pending_selection_updates_) {
    if (existing.id == id) {
      existing.rects = std::move(rects);
      existing.color = color;
      return;
    }
  }
  pending_selection_updates_.push_back(MountSetTextSelection{id, std::move(rects), color});
}

void Core::recompute_selection_visuals() {
  std::unordered_map<NodeId, SelectionVisual> next_visuals;

  if (selection_.scope_root != kInvalidNodeId) {
    std::vector<NodeId> texts;
    collect_scope_text_nodes(selection_.scope_root, texts);

    auto find_idx = [&](NodeId id) -> int32_t {
      for (size_t i = 0; i < texts.size(); ++i) {
        if (texts[i] == id) return static_cast<int32_t>(i);
      }
      return -1;
    };

    auto less_pt = [&](const SelectionPoint& a, const SelectionPoint& b) -> bool {
      int32_t ia = find_idx(a.text_node);
      int32_t ib = find_idx(b.text_node);
      if (ia != ib) return ia < ib;
      return a.byte_offset < b.byte_offset;
    };

    SelectionPoint lo = selection_.anchor;
    SelectionPoint hi = selection_.focus;
    if (selection_.granularity != SelectionGranularity::Character) {
      // Keep original anchor word/line selected when extending in either direction
      if (less_pt(selection_.focus, selection_.anchor)) {
        lo = selection_.focus;
        hi = selection_.anchor_end;
      } else if (less_pt(selection_.anchor_end, selection_.focus)) {
        lo = selection_.anchor;
        hi = selection_.focus;
      } else {
        lo = selection_.anchor;
        hi = selection_.anchor_end;
      }
    } else if (less_pt(hi, lo)) {
      std::swap(lo, hi);
    }

    int32_t lo_idx = find_idx(lo.text_node);
    int32_t hi_idx = find_idx(hi.text_node);

    if (lo_idx >= 0 && hi_idx >= 0 && (lo_idx < hi_idx || lo.byte_offset < hi.byte_offset)) {
      for (int32_t i = lo_idx; i <= hi_idx; ++i) {
        NodeId tid = texts[static_cast<size_t>(i)];
        const Node* tn = get_node(tid);
        if (!tn) continue;
        const auto* tx = get_extra<TextExtra>(*tn);
        if (!tx || !tx->last_prepared_text) continue;
        uint32_t s = (i == lo_idx) ? std::min(lo.byte_offset, tx->last_prepared_text->text_byte_len) : 0;
        uint32_t e = (i == hi_idx) ? std::min(hi.byte_offset, tx->last_prepared_text->text_byte_len)
                                   : tx->last_prepared_text->text_byte_len;
        if (s < e) {
          auto rects = tx->last_prepared_text->selection_rects(s, e);
          if (!rects.empty()) {
            Color c = effective_selection_color(tid, selection_.scope_root);
            next_visuals.emplace(tid, SelectionVisual{std::move(rects), c});
          }
        }
      }
    }
  }

  // Clear previously highlighted nodes that are no longer selected
  for (const auto& [old_id, _] : selection_.active_visuals) {
    if (!next_visuals.contains(old_id)) {
      if (const Node* n = get_node(old_id); n && n->mounted) {
        queue_selection_update(old_id, {}, Color::transparent());
      }
    }
  }

  // Emit updates only for nodes whose rects or color changed
  for (const auto& [nid, vis] : next_visuals) {
    auto it = selection_.active_visuals.find(nid);
    if (it == selection_.active_visuals.end() || !(it->second == vis)) {
      queue_selection_update(nid, vis.rects, vis.color);
    }
  }

  selection_.active_visuals = std::move(next_visuals);
}

void Core::invalidate_selection_for_node(NodeId id) {
  if (selection_.scope_root == kInvalidNodeId) return;
  if (selection_.scope_root == id || selection_.anchor.text_node == id ||
      selection_.focus.text_node == id || selection_.active_visuals.contains(id) ||
      is_node_descendant_of(selection_.scope_root, id)) {
    clear_selection();
  }
}

void Core::clear_selection() {
  NodeId prev_scope = selection_.scope_root;
  if (prev_scope == kInvalidNodeId && selection_.active_visuals.empty()) {
    selection_.dragging = false;
    notify_selection_change();
    return;
  }
  selection_.scope_root = kInvalidNodeId;
  selection_.anchor = SelectionPoint{};
  selection_.anchor_end = SelectionPoint{};
  selection_.focus = SelectionPoint{};
  selection_.granularity = SelectionGranularity::Character;
  selection_.dragging = false;
  recompute_selection_visuals();
  notify_selection_change(prev_scope);
}

void Core::notify_selection_change(NodeId cleared_scope) {
  NodeId scope = selection_.scope_root != kInvalidNodeId ? selection_.scope_root : cleared_scope;
  bool wants = false;
  if (scope != kInvalidNodeId) {
    if (const Node* sn = get_node(scope)) {
      if (sn->tag == Tag::Selectable) {
        if (const auto* sx = get_extra<SelectableExtra>(*sn)) {
          wants = sx->props.has_on_selection_change;
        }
      } else if (sn->tag == Tag::Text) {
        if (const auto* tx = get_extra<TextExtra>(*sn)) {
          wants = tx->props.has_on_selection_change;
        }
      }
    }
  }
  if (!wants) {
    selection_.last_notified_empty = true;
    return;
  }

  std::string text = selected_text();
  Bounds union_rect{};
  bool has_rect = false;
  if (!text.empty()) {
    for (const auto& [tid, vis] : selection_.active_visuals) {
      if (vis.rects.empty()) continue;
      auto orig = node_viewport_origin(tid);
      if (!orig.has_value()) continue;
      for (const auto& r : vis.rects) {
        Bounds vb{orig->x + r.x, orig->y + r.y, r.width, r.height};
        if (!has_rect) {
          union_rect = vb;
          has_rect = true;
        } else {
          float x0 = std::min(union_rect.x, vb.x);
          float y0 = std::min(union_rect.y, vb.y);
          float x1 = std::max(union_rect.x + union_rect.width, vb.x + vb.width);
          float y1 = std::max(union_rect.y + union_rect.height, vb.y + vb.height);
          union_rect = Bounds{x0, y0, x1 - x0, y1 - y0};
        }
      }
    }
  }

  bool empty = text.empty();
  bool bounds_same = (selection_.last_notified_has_bounds == has_rect) &&
                     (!has_rect || union_rect.approx_equal(selection_.last_notified_bounds));
  if (selection_.last_notified_empty == empty &&
      selection_.last_notified_dragging == selection_.dragging &&
      selection_.last_notified_text == text && bounds_same) {
    return;
  }
  selection_.last_notified_empty = empty;
  selection_.last_notified_text = text;
  selection_.last_notified_has_bounds = has_rect;
  selection_.last_notified_bounds = union_rect;
  selection_.last_notified_dragging = selection_.dragging;
  pending_selection_event_ =
      SelectionChangeEvent{scope, std::move(text), union_rect, has_rect, selection_.dragging};
}

void Core::handle_pointer_down(NodeId hit_node, const PointerEvent& ev) {
  if (ev.button != 0) return;

  NodeId scope = find_selection_scope(hit_node);
  if (scope == kInvalidNodeId) {
    clear_selection();
    return;
  }

  Point scroll_shift{};
  Point vp_pt{ev.client_x, ev.client_y};
  if (auto orig = node_viewport_origin(hit_node)) {
    if (ev.client_x == 0.0f && ev.client_y == 0.0f && (ev.x != 0.0f || ev.y != 0.0f)) {
      vp_pt = Point{orig->x + ev.x, orig->y + ev.y};
    } else {
      scroll_shift = Point{(ev.client_x - ev.x) - orig->x, (ev.client_y - ev.y) - orig->y};
    }
  }

  bool is_word_or_line = (ev.click_count >= 2);
  auto hit = hit_test_scope(scope, vp_pt, scroll_shift, /*char_box=*/is_word_or_line);
  if (!hit.has_value()) {
    clear_selection();
    return;
  }

  if (ev.shift && ev.click_count <= 1 && selection_.scope_root == scope &&
      selection_.anchor.text_node != kInvalidNodeId) {
    selection_.focus = *hit;
    selection_.granularity = SelectionGranularity::Character;
    selection_.dragging = true;
    selection_.pointer_id = ev.pointer_id;
    selection_.scroll_shift = scroll_shift;
    recompute_selection_visuals();
    notify_selection_change();
    return;
  }

  selection_.scope_root = scope;
  selection_.dragging = true;
  selection_.pointer_id = ev.pointer_id;
  selection_.scroll_shift = scroll_shift;

  const Node* tn = get_node(hit->text_node);
  const auto* tx = tn ? get_extra<TextExtra>(*tn) : nullptr;
  if (ev.click_count >= 3 && tx && tx->last_prepared_text) {
    TextRange lr = tx->last_prepared_text->line_range(hit->byte_offset);
    selection_.granularity = SelectionGranularity::Line;
    selection_.anchor = SelectionPoint{hit->text_node, lr.start};
    selection_.anchor_end = SelectionPoint{hit->text_node, lr.end};
    selection_.focus = selection_.anchor_end;
  } else if (ev.click_count == 2 && tx && tx->last_prepared_text) {
    TextRange wr = tx->last_prepared_text->word_range(hit->byte_offset);
    selection_.granularity = SelectionGranularity::Word;
    selection_.anchor = SelectionPoint{hit->text_node, wr.start};
    selection_.anchor_end = SelectionPoint{hit->text_node, wr.end};
    selection_.focus = selection_.anchor_end;
  } else {
    selection_.granularity = SelectionGranularity::Character;
    selection_.anchor = *hit;
    selection_.anchor_end = *hit;
    selection_.focus = *hit;
  }

  recompute_selection_visuals();
  notify_selection_change();
}

void Core::handle_pointer_move(NodeId hit_node, const PointerEvent& ev) {
  if (!selection_.dragging || selection_.pointer_id != ev.pointer_id ||
      selection_.scope_root == kInvalidNodeId) {
    return;
  }

  Point vp_pt{ev.client_x, ev.client_y};
  if (ev.client_x == 0.0f && ev.client_y == 0.0f && (ev.x != 0.0f || ev.y != 0.0f)) {
    if (auto orig = node_viewport_origin(hit_node)) {
      vp_pt = Point{orig->x + ev.x + selection_.scroll_shift.x,
                    orig->y + ev.y + selection_.scroll_shift.y};
    }
  }

  bool char_box = (selection_.granularity != SelectionGranularity::Character);
  auto hit = hit_test_scope(selection_.scope_root, vp_pt, selection_.scroll_shift, char_box);
  if (!hit.has_value()) return;

  if (selection_.granularity != SelectionGranularity::Character) {
    const Node* tn = get_node(hit->text_node);
    const auto* tx = tn ? get_extra<TextExtra>(*tn) : nullptr;
    if (tx && tx->last_prepared_text) {
      TextRange range = (selection_.granularity == SelectionGranularity::Line)
                            ? tx->last_prepared_text->line_range(hit->byte_offset)
                            : tx->last_prepared_text->word_range(hit->byte_offset);
      std::vector<NodeId> texts;
      collect_scope_text_nodes(selection_.scope_root, texts);
      auto idx_of = [&](NodeId id) -> int32_t {
        for (size_t i = 0; i < texts.size(); ++i) {
          if (texts[i] == id) return static_cast<int32_t>(i);
        }
        return -1;
      };
      int32_t hit_i = idx_of(hit->text_node);
      int32_t anc_i = idx_of(selection_.anchor.text_node);
      bool before_anchor =
          (hit_i < anc_i) || (hit_i == anc_i && range.start < selection_.anchor.byte_offset);
      selection_.focus = SelectionPoint{hit->text_node, before_anchor ? range.start : range.end};
    }
  } else {
    selection_.focus = *hit;
  }

  recompute_selection_visuals();
  notify_selection_change();
}

void Core::handle_pointer_up(NodeId /*hit_node*/, const PointerEvent& ev) {
  if (selection_.dragging && selection_.pointer_id == ev.pointer_id) {
    selection_.dragging = false;
    notify_selection_change();
  }
}

bool Core::is_selecting(int32_t pointer_id) const noexcept {
  return selection_.dragging && selection_.pointer_id == pointer_id;
}

bool Core::has_selection() const noexcept {
  return !selection_.active_visuals.empty();
}

std::string Core::selected_text() const {
  if (selection_.scope_root == kInvalidNodeId) return {};
  std::vector<NodeId> texts;
  collect_scope_text_nodes(selection_.scope_root, texts);

  auto find_idx = [&](NodeId id) -> int32_t {
    for (size_t i = 0; i < texts.size(); ++i) {
      if (texts[i] == id) return static_cast<int32_t>(i);
    }
    return -1;
  };

  auto less_pt = [&](const SelectionPoint& a, const SelectionPoint& b) -> bool {
    int32_t ia = find_idx(a.text_node);
    int32_t ib = find_idx(b.text_node);
    if (ia != ib) return ia < ib;
    return a.byte_offset < b.byte_offset;
  };

  SelectionPoint lo = selection_.anchor;
  SelectionPoint hi = selection_.focus;
  if (selection_.granularity != SelectionGranularity::Character) {
    if (less_pt(selection_.focus, selection_.anchor)) {
      lo = selection_.focus;
      hi = selection_.anchor_end;
    } else if (less_pt(selection_.anchor_end, selection_.focus)) {
      lo = selection_.anchor;
      hi = selection_.focus;
    } else {
      lo = selection_.anchor;
      hi = selection_.anchor_end;
    }
  } else if (less_pt(hi, lo)) {
    std::swap(lo, hi);
  }

  int32_t lo_idx = find_idx(lo.text_node);
  int32_t hi_idx = find_idx(hi.text_node);
  if (lo_idx < 0 || hi_idx < 0 || (lo_idx == hi_idx && lo.byte_offset >= hi.byte_offset)) {
    return {};
  }

  std::string out;
  for (int32_t i = lo_idx; i <= hi_idx; ++i) {
    NodeId tid = texts[static_cast<size_t>(i)];
    const Node* tn = get_node(tid);
    if (!tn) continue;
    const auto* tx = get_extra<TextExtra>(*tn);
    if (!tx || !tx->last_prepared_text) continue;
    uint32_t s = (i == lo_idx) ? std::min(lo.byte_offset, tx->last_prepared_text->text_byte_len) : 0;
    uint32_t e = (i == hi_idx) ? std::min(hi.byte_offset, tx->last_prepared_text->text_byte_len)
                               : tx->last_prepared_text->text_byte_len;
    if (i == hi_idx && s == e && hi_idx > lo_idx) continue;
    std::string piece = tx->last_prepared_text->slice_text(s, e);
    if (!out.empty()) out.push_back('\n');
    out += piece;
  }
  return out;
}

std::optional<Bounds> Core::node_frame(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || !node->has_last_frame) return std::nullopt;
  return node->last_frame;
}

const Style* Core::node_style(NodeId id) const noexcept {
  const Node* node = get_node(id);
  return node ? &node->style : nullptr;
}

std::optional<Point> Core::node_viewport_origin(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node) return std::nullopt;
  if (id == kRootNodeId) return Point{0.0f, 0.0f};
  if (!node->has_last_frame && !node->yg_node) return std::nullopt;

  Points ox = 0.0f;
  Points oy = 0.0f;
  NodeId cur = id;
  while (cur != kInvalidNodeId && cur != kRootNodeId) {
    const Node* n = get_node(cur);
    if (!n) break;
    if (n->tag == Tag::Overlay || n->tag == Tag::Window) {
      if (n->tag == Tag::Overlay && n->has_last_frame) {
        ox += n->last_frame.x;
        oy += n->last_frame.y;
      }
      break;
    }
    if (cur != id && n->tag == Tag::Scroll) {
      if (const auto* sx = get_extra<ScrollExtra>(*n); sx && sx->has_last_scroll_offset) {
        ox -= sx->last_scroll_offset.x;
        oy -= sx->last_scroll_offset.y;
      }
    }
    if (n->yg_node) {
      ox += YGNodeLayoutGetLeft(n->yg_node);
      oy += YGNodeLayoutGetTop(n->yg_node);
    } else if (n->has_last_frame) {
      ox += n->last_frame.x;
      oy += n->last_frame.y;
    }
    cur = n->parent;
  }
  return Point{ox, oy};
}

std::optional<NodeMeasure> Core::node_measure(NodeId id) const noexcept {
  auto frame = node_frame(id);
  if (!frame.has_value()) return std::nullopt;
  auto origin = node_viewport_origin(id);
  return NodeMeasure{*frame, origin.value_or(Point{frame->x, frame->y})};
}

std::optional<Size> Core::node_scroll_content_size(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || node->tag != Tag::Scroll) return std::nullopt;
  const auto* sx = get_extra<ScrollExtra>(*node);
  if (!sx || !sx->has_last_content_size) return std::nullopt;
  return sx->last_content_size;
}

std::optional<Point> Core::node_scroll_offset(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || node->tag != Tag::Scroll) return std::nullopt;
  const auto* sx = get_extra<ScrollExtra>(*node);
  if (!sx || !sx->has_last_scroll_offset) return std::nullopt;
  return sx->last_scroll_offset;
}

std::optional<ScrollMetrics> Core::node_scroll_metrics(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || node->tag != Tag::Scroll) return std::nullopt;
  const auto* sx = get_extra<ScrollExtra>(*node);
  ScrollMetrics m;
  if (sx && sx->has_last_scroll_offset) {
    m.x = sx->last_scroll_offset.x;
    m.y = sx->last_scroll_offset.y;
  }
  if (node->has_last_frame) {
    m.viewport_width = node->last_frame.width;
    m.viewport_height = node->last_frame.height;
  }
  if (sx && sx->has_last_content_size) {
    m.content_width = sx->last_content_size.width;
    m.content_height = sx->last_content_size.height;
  }
  return m;
}

bool Core::node_scroll_is_horizontal(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || node->tag != Tag::Scroll) return false;
  const auto* sx = get_extra<ScrollExtra>(*node);
  return sx ? sx->config.horizontal : false;
}

void Core::record_scroll_offset(NodeId id, Point offset) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Scroll) return;
  auto& sx = ensure_extra<ScrollExtra>(*node);
  sx.last_scroll_offset = offset;
  sx.has_last_scroll_offset = true;
}

std::optional<std::string> Core::node_plain_text(NodeId id) const {
  const Node* node = get_node(id);
  if (!node) return std::nullopt;
  if (node->kind == NodeKind::TextFragment) return node->text_content;
  if (node->tag == Tag::Text) {
    if (const auto* tx = get_extra<TextExtra>(*node)) {
      return tx->cached_attributed_text.plain_text();
    }
  }
  return std::nullopt;
}

bool Core::node_exists(NodeId id) const noexcept {
  return get_node(id) != nullptr;
}

size_t Core::node_count() const noexcept {
  size_t count = 0;
  for (const auto& slot : slots_) {
    if (slot.has_value()) ++count;
  }
  return count;
}

void Core::refresh_input_layout(Node& node, const Bounds& frame, bool force_layout) {
  auto& ix = ensure_extra<InputExtra>(node);
  if (!force_layout && !ix.layout_dirty && ix.prepared_text) return;

  Size inner = resolve_input_inner_size(node, frame);
  Points wrap_w = ix.props.multiline ? std::max(1.0f, inner.width) : 0.0f;
  Points single_line_h = ix.props.line_height.value_or(std::ceil(ix.props.font_size * 1.4f));

  bool showing_placeholder = false;
  AttributedText display_attr = ix.editor.build_display_text(ix.props, showing_placeholder);
  Size measured{0.0f, single_line_h};
  if (!display_attr.empty() && text_engine_) {
    measured = text_engine_->measure(display_attr, wrap_w);
    measured.height = std::max(single_line_h, std::ceil(measured.height));
  }
  if (text_engine_) {
    ix.prepared_text = text_engine_->layout_with_metrics(display_attr, wrap_w, measured.height);
  }
  if (ix.prepared_text && !ix.prepared_text->lines.empty()) {
    Points max_w = 0.0f;
    Points max_h = single_line_h;
    for (const auto& ln : ix.prepared_text->lines) {
      max_w = std::max(max_w, ln.x + ln.width);
      max_h = std::max(max_h, ln.y + ln.height);
    }
    ix.content_size = Size{std::max(measured.width, std::ceil(max_w)),
                           std::max(measured.height, std::ceil(max_h))};
  } else {
    ix.content_size = measured;
  }
  ix.editor.clamp_scroll(ix.props.multiline, ix.content_size, inner);
  ix.layout_dirty = false;
}

InputRenderState Core::build_input_render_state(const Node& node,
                                                const InputExtra& ix,
                                                const Bounds& /*frame*/) const {
  InputRenderState st;
  st.text_layout = ix.prepared_text;
  st.showing_placeholder =
      ix.editor.text().empty() && ix.editor.preedit().empty() && !ix.props.placeholder.empty();
  st.focused = ix.focused;
  st.multiline = ix.props.multiline;
  st.editable = ix.props.editable;
  st.scroll_offset = ix.editor.scroll_offset();
  st.content_size = ix.content_size;
  st.padding = resolve_input_padding(node);
  st.caret_color = ix.props.caret_color.value_or(ix.props.color);
  st.selection_color = ix.props.selection_color;
  st.preedit = ix.editor.preedit();

  Points fallback_lh = ix.props.line_height.value_or(std::ceil(ix.props.font_size * 1.4f));
  bool has_content = !ix.editor.text().empty() || !ix.editor.preedit().empty();
  if (ix.prepared_text && has_content) {
    uint32_t disp_caret = ix.editor.logical_to_display_byte(
        ix.editor.caret(), ix.props, /*include_preedit_cursor=*/true);
    st.caret_rect =
        ix.prepared_text->caret_rect(disp_caret, fallback_lh, ix.editor.caret_affinity_upstream());
    if (ix.editor.has_selection() && ix.editor.preedit().empty()) {
      auto [a, b] = ix.editor.selection_range();
      uint32_t da = ix.editor.logical_to_display_byte(a, ix.props);
      uint32_t db = ix.editor.logical_to_display_byte(b, ix.props);
      st.selection_rects = ix.prepared_text->selection_rects(da, db);
    }
  } else {
    st.caret_rect = Bounds{0.0f, 0.0f, 2.0f, fallback_lh};
  }
  return st;
}

bool Core::is_input_node(NodeId id) const noexcept {
  const Node* node = get_node(id);
  return node != nullptr && node->kind == NodeKind::Element && node->tag == Tag::Input;
}

void Core::set_keyboard_focus_modality(bool keyboard) {
  keyboard_focus_modality_ = keyboard;
}

void Core::set_focused_node(NodeId id) {
  const bool same_node = (focused_node_ == id);
  if (same_node) {
    // Even if focused node didn't change, modality (pointer -> keyboard) may update focus_visible.
    if (focused_node_ != kInvalidNodeId) {
      if (Node* cur = get_node(focused_node_); cur && cur->interaction && cur->interaction->focused) {
        bool want_vis = keyboard_focus_modality_ || cur->tag == Tag::Input;
        if (cur->interaction->focus_visible != want_vis) {
          cur->interaction->focus_visible = want_vis;
          recompute_interactive_style(*cur);
        }
      }
    }
    return;
  }

  NodeId prev_id = focused_node_;
  focused_node_ = id;

  // Clear direct focus + focus_visible on previous focused node, and walk its ancestors to clear
  // focus_within (except ancestors that remain ancestors of the new focused node).
  if (prev_id != kInvalidNodeId) {
    if (Node* prev = get_node(prev_id)) {
      if (prev->tag == Tag::Input) {
        auto& ix = ensure_extra<InputExtra>(*prev);
        if (ix.focused) {
          ix.focused = false;
          ix.render_dirty = true;
          mark_dirty_node(prev->id);
        }
      }
      if (prev->interaction) {
        bool changed = false;
        if (prev->interaction->focused) {
          prev->interaction->focused = false;
          changed = true;
        }
        if (prev->interaction->focus_visible) {
          prev->interaction->focus_visible = false;
          changed = true;
        }
        bool still_within = (focused_node_ != kInvalidNodeId) &&
                            (focused_node_ == prev->id || is_node_descendant_of(focused_node_, prev->id));
        if (prev->interaction->focus_within != still_within) {
          prev->interaction->focus_within = still_within;
          changed = true;
        }
        if (changed) recompute_interactive_style(*prev);
      }
      NodeId anc = prev->parent;
      while (anc != kInvalidNodeId) {
        Node* a = get_node(anc);
        if (!a) break;
        bool still_within = (focused_node_ != kInvalidNodeId) &&
                            (focused_node_ == a->id || is_node_descendant_of(focused_node_, a->id));
        if (a->interaction && a->interaction->focus_within != still_within) {
          a->interaction->focus_within = still_within;
          recompute_interactive_style(*a);
        }
        anc = a->parent;
      }
    }
  }

  // Apply direct focus + focus_visible on new focused node, and walk ancestors for focus_within.
  if (focused_node_ != kInvalidNodeId) {
    if (Node* next = get_node(focused_node_)) {
      if (next->tag == Tag::Input) {
        auto& ix = ensure_extra<InputExtra>(*next);
        if (!ix.focused) {
          ix.focused = true;
          ix.render_dirty = true;
          mark_dirty_node(next->id);
        }
      }
      if (next->interaction) {
        bool changed = false;
        bool want_focus = !next->interaction->disabled;
        bool want_vis = want_focus && (keyboard_focus_modality_ || next->tag == Tag::Input);
        if (next->interaction->focused != want_focus) {
          next->interaction->focused = want_focus;
          changed = true;
        }
        if (next->interaction->focus_visible != want_vis) {
          next->interaction->focus_visible = want_vis;
          changed = true;
        }
        if (!next->interaction->focus_within) {
          next->interaction->focus_within = true;
          changed = true;
        }
        if (changed) recompute_interactive_style(*next);
      }
      NodeId anc = next->parent;
      while (anc != kInvalidNodeId) {
        Node* a = get_node(anc);
        if (!a) break;
        if (a->interaction && !a->interaction->focus_within) {
          a->interaction->focus_within = true;
          recompute_interactive_style(*a);
        }
        anc = a->parent;
      }
    }
  }
}

bool Core::input_has_on_paste(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return false;
  const auto* ix = get_extra<InputExtra>(*node);
  return ix ? ix->props.has_on_paste : false;
}

InputEditResult Core::handle_input_key_down(NodeId id, const KeyEvent& ev) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return {};
  auto& ix = ensure_extra<InputExtra>(*node);
  Bounds frame = node->has_last_frame ? node->last_frame : Bounds{};
  if (ix.layout_dirty || !ix.prepared_text) {
    refresh_input_layout(*node, frame, /*force_layout=*/true);
  }
  Size inner = resolve_input_inner_size(*node, frame);
  const PreparedText* layout_ptr =
      (!ix.editor.text().empty() || !ix.editor.preedit().empty()) ? ix.prepared_text.get() : nullptr;

  InputEditResult res = ix.editor.handle_key_down(ev, ix.props, layout_ptr, inner);
  if (res.text_changed) {
    ix.props.value = ix.editor.text();
    ix.layout_dirty = true;
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    if (ix.props.multiline && ix.props.auto_grow) {
      if (node->yg_node) YGNodeMarkDirty(node->yg_node);
      layout_dirty_ = true;
    }
  } else if (res.visual_changed) {
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    mark_dirty_node(node->id);
  }
  return res;
}

InputEditResult Core::handle_input_paste(NodeId id, std::string_view text) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return {};
  auto& ix = ensure_extra<InputExtra>(*node);
  InputEditResult res = ix.editor.insert_text(text, ix.props);
  if (res.text_changed) {
    ix.props.value = ix.editor.text();
    ix.layout_dirty = true;
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    if (ix.props.multiline && ix.props.auto_grow) {
      if (node->yg_node) YGNodeMarkDirty(node->yg_node);
      layout_dirty_ = true;
    }
  }
  return res;
}

bool Core::handle_input_ime_preedit(NodeId id, std::string_view preedit, uint32_t cursor_bytes) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return false;
  auto& ix = ensure_extra<InputExtra>(*node);
  if (!ix.props.editable) return false;
  if (!ix.editor.set_preedit(preedit, cursor_bytes)) return false;
  ix.layout_dirty = true;
  ix.render_dirty = true;
  ix.scroll_to_caret = true;
  mark_dirty_node(node->id);
  if (ix.props.multiline && ix.props.auto_grow) {
    if (node->yg_node) YGNodeMarkDirty(node->yg_node);
    layout_dirty_ = true;
  }
  return true;
}

InputEditResult Core::handle_input_ime_commit(NodeId id, std::string_view text) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return {};
  auto& ix = ensure_extra<InputExtra>(*node);
  if (!ix.props.editable) return {};
  InputEditResult res = ix.editor.commit_ime(text, ix.props);
  if (res.text_changed) {
    ix.props.value = ix.editor.text();
    ix.layout_dirty = true;
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    node->extra_dirty = true;
    mark_dirty_node(node->id);
    if (ix.props.multiline && ix.props.auto_grow) {
      if (node->yg_node) YGNodeMarkDirty(node->yg_node);
      layout_dirty_ = true;
    }
  } else if (res.visual_changed) {
    ix.layout_dirty = true;
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    mark_dirty_node(node->id);
    if (ix.props.multiline && ix.props.auto_grow) {
      if (node->yg_node) YGNodeMarkDirty(node->yg_node);
      layout_dirty_ = true;
    }
  }
  return res;
}

bool Core::handle_input_pointer_down(NodeId id,
                                     Points local_x,
                                     Points local_y,
                                     bool shift,
                                     int click_count) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return false;
  auto& ix = ensure_extra<InputExtra>(*node);
  Bounds frame = node->has_last_frame ? node->last_frame : Bounds{};
  if (ix.layout_dirty || !ix.prepared_text) {
    refresh_input_layout(*node, frame, /*force_layout=*/true);
  }
  Edges pad = resolve_input_padding(*node);
  const auto& bw = node->style.view.border_widths;
  Points cx = local_x - *pad.left - bw.left + ix.editor.scroll_offset().x;
  Points cy = local_y - *pad.top - bw.top + ix.editor.scroll_offset().y;
  const PreparedText* layout_ptr =
      (!ix.editor.text().empty() || !ix.editor.preedit().empty()) ? ix.prepared_text.get() : nullptr;

  bool changed = ix.editor.handle_pointer_down(cx, cy, shift, click_count, ix.props, layout_ptr);
  if (changed) {
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    mark_dirty_node(node->id);
  }
  return changed;
}

bool Core::handle_input_pointer_move(NodeId id, Points local_x, Points local_y) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return false;
  auto& ix = ensure_extra<InputExtra>(*node);
  if (!ix.editor.dragging()) return false;
  Bounds frame = node->has_last_frame ? node->last_frame : Bounds{};
  if (ix.layout_dirty || !ix.prepared_text) {
    refresh_input_layout(*node, frame, /*force_layout=*/true);
  }
  Edges pad = resolve_input_padding(*node);
  const auto& bw = node->style.view.border_widths;
  Points cx = local_x - *pad.left - bw.left + ix.editor.scroll_offset().x;
  Points cy = local_y - *pad.top - bw.top + ix.editor.scroll_offset().y;
  const PreparedText* layout_ptr =
      (!ix.editor.text().empty() || !ix.editor.preedit().empty()) ? ix.prepared_text.get() : nullptr;

  bool changed = ix.editor.handle_pointer_move(cx, cy, ix.props, layout_ptr);
  if (changed) {
    ix.render_dirty = true;
    ix.scroll_to_caret = true;
    mark_dirty_node(node->id);
  }
  return changed;
}

void Core::handle_input_pointer_up(NodeId id) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return;
  auto& ix = ensure_extra<InputExtra>(*node);
  ix.editor.handle_pointer_up();
}

bool Core::handle_input_scroll(NodeId id, Points dx, Points dy) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return false;
  auto& ix = ensure_extra<InputExtra>(*node);
  Bounds frame = node->has_last_frame ? node->last_frame : Bounds{};
  if (ix.layout_dirty || !ix.prepared_text) {
    refresh_input_layout(*node, frame, /*force_layout=*/true);
  }
  Size inner = resolve_input_inner_size(*node, frame);
  if (ix.editor.scroll_by(dx, dy, ix.props.multiline, ix.content_size, inner)) {
    ix.render_dirty = true;
    mark_dirty_node(node->id);
    return true;
  }
  return false;
}

NodeId Core::hit_test_span_owner(NodeId text_node, Points local_x, Points local_y) const {
  const Node* tn = get_node(text_node);
  if (!tn || tn->tag != Tag::Text) return kInvalidNodeId;
  const auto* tx = get_extra<TextExtra>(*tn);
  if (!tx || !tx->last_prepared_text) return kInvalidNodeId;
  const auto& prep = *tx->last_prepared_text;
  if (prep.span_ranges.empty() || prep.lines.empty() || prep.clusters.empty()) {
    return kInvalidNodeId;
  }

  // Require the point to fall within an actual line and cluster box (not trailing whitespace).
  const TextLine* hit_line = nullptr;
  for (const auto& ln : prep.lines) {
    if (local_y >= ln.y && local_y <= ln.y + ln.height) {
      hit_line = &ln;
      break;
    }
  }
  if (!hit_line) return kInvalidNodeId;

  uint32_t off = UINT32_MAX;
  for (const auto& cl : prep.clusters) {
    if (cl.byte_start < hit_line->byte_start || cl.byte_end > hit_line->byte_end) continue;
    if (local_x >= cl.x && local_x <= cl.x + cl.width) {
      off = cl.byte_start;
      break;
    }
  }
  if (off == UINT32_MAX) return kInvalidNodeId;

  size_t lo = 0;
  size_t hi = prep.span_ranges.size();
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    const auto& r = prep.span_ranges[mid];
    if (off < r.start_byte) hi = mid;
    else if (off >= r.end_byte) lo = mid + 1;
    else return r.owner_element;
  }
  return kInvalidNodeId;
}

NodeId Core::hit_test_span(NodeId text_node, Points local_x, Points local_y) const {
  NodeId owner_id = hit_test_span_owner(text_node, local_x, local_y);
  if (owner_id == kInvalidNodeId || owner_id == text_node) return kInvalidNodeId;
  const Node* owner = get_node(owner_id);
  return (owner && owner->event_mask.has(EventMask::kPress)) ? owner_id : kInvalidNodeId;
}

void Core::handle_span_hover(NodeId text_node, Points local_x, Points local_y, bool inside) {
  Node* tn = get_node(text_node);
  if (!tn || tn->tag != Tag::Text) return;
  auto* tx = get_extra<TextExtra>(*tn);
  if (!tx) return;

  NodeId next_span = kInvalidNodeId;
  if (inside && tx->has_hover_spans) {
    NodeId owner_id = hit_test_span_owner(text_node, local_x, local_y);
    if (owner_id != kInvalidNodeId && owner_id != text_node && node_wants_hover(owner_id)) {
      next_span = owner_id;
    }
  }
  if (tx->hovered_span == next_span) return;
  if (tx->hovered_span != kInvalidNodeId) {
    set_node_hovered(tx->hovered_span, false);
  }
  tx->hovered_span = next_span;
  if (next_span != kInvalidNodeId) {
    set_node_hovered(next_span, true);
  }
}

std::optional<Bounds> Core::node_caret_rect(NodeId id, const InputProps* override_props) {
  Node* node = get_node(id);
  if (!node || node->tag != Tag::Input || !node->has_last_frame) return std::nullopt;
  auto origin = node_viewport_origin(id);
  if (!origin.has_value()) return std::nullopt;

  auto& ix = ensure_extra<InputExtra>(*node);
  Bounds frame = node->last_frame;
  Edges pad = resolve_input_padding(*node);
  const auto& bw = node->style.view.border_widths;
  Size inner = resolve_input_inner_size(*node, frame);

  InputProps effective_props = ix.props;
  if (override_props) {
    effective_props = *override_props;
    if (node->style.color.has_value()) effective_props.color = *node->style.color;
    if (node->style.font_size.has_value()) effective_props.font_size = *node->style.font_size;
    if (node->style.font_weight.has_value()) effective_props.font_weight = *node->style.font_weight;
    if (node->style.font_style.has_value()) effective_props.font_style = *node->style.font_style;
    if (node->style.letter_spacing.has_value()) effective_props.letter_spacing = *node->style.letter_spacing;
    if (node->style.line_height.has_value()) effective_props.line_height = *node->style.line_height;
    if (node->style.text_align.has_value()) effective_props.text_align = *node->style.text_align;
    if (node->style.font_family.has_value()) effective_props.font_family = *node->style.font_family;
    effective_props.padding = node->style.padding;
  }

  Points fallback_lh =
      effective_props.line_height.value_or(std::ceil(effective_props.font_size * 1.4f));
  Bounds local_caret{0.0f, 0.0f, 2.0f, fallback_lh};
  Point scroll = ix.editor.scroll_offset();

  if (override_props && override_props->value != ix.editor.text()) {
    // Ephemeral caret calculation for pending external value prop update before commit.
    InputEditor temp_editor;
    temp_editor.sync_external_value(override_props->value);
    bool showing_ph = false;
    AttributedText attr = temp_editor.build_display_text(effective_props, showing_ph);
    Points wrap_w = effective_props.multiline ? std::max(1.0f, inner.width) : 0.0f;
    if (!attr.empty() && text_engine_) {
      Size sz = text_engine_->measure(attr, wrap_w);
      auto prep = text_engine_->layout_with_metrics(attr, wrap_w, std::max(fallback_lh, sz.height));
      if (prep) {
        uint32_t disp = temp_editor.logical_to_display_byte(temp_editor.caret(), effective_props, true);
        local_caret = prep->caret_rect(disp, fallback_lh, false);
        temp_editor.ensure_caret_visible(
            effective_props.multiline, local_caret, sz, inner);
        scroll = temp_editor.scroll_offset();
      }
    }
  } else {
    if (ix.layout_dirty || !ix.prepared_text) {
      refresh_input_layout(*node, frame, /*force_layout=*/true);
    }
    bool has_content = !ix.editor.text().empty() || !ix.editor.preedit().empty();
    if (ix.prepared_text && has_content) {
      uint32_t disp = ix.editor.logical_to_display_byte(ix.editor.caret(), ix.props, true);
      local_caret =
          ix.prepared_text->caret_rect(disp, fallback_lh, ix.editor.caret_affinity_upstream());
    }
    if (ix.scroll_to_caret) {
      ix.editor.ensure_caret_visible(ix.props.multiline, local_caret, ix.content_size, inner);
      scroll = ix.editor.scroll_offset();
    }
  }

  Points vx = origin->x + bw.left + *pad.left + local_caret.x - scroll.x;
  Points vy = origin->y + bw.top + *pad.top + local_caret.y - scroll.y;
  return Bounds{vx, vy, local_caret.width, local_caret.height};
}

std::optional<std::string> Core::input_text(NodeId id) const {
  const Node* node = get_node(id);
  if (!node || node->tag != Tag::Input) return std::nullopt;
  const auto* ix = get_extra<InputExtra>(*node);
  if (!ix) return std::string{};
  return ix->editor.text();
}

}  // namespace cppsh
