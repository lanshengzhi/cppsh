#include "cppsh/core/core.hpp"

#include <yoga/Yoga.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace cppsh {

namespace {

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
  }
  return ViewKind::View;
}

void apply_edges(YGNodeRef node,
                 const Edges& edges,
                 void (*set_fn)(YGNodeRef, YGEdge, float)) noexcept {
  auto set_one = [&](YGEdge edge, const std::optional<Points>& val) {
    if (val.has_value()) {
      set_fn(node, edge, *val);
    } else {
      set_fn(node, edge, YGUndefined);
    }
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

struct MeasureContext {
  Core* core = nullptr;
  NodeId id = kInvalidNodeId;
};

}  // namespace

Core::Core(std::shared_ptr<TextEngine> text_engine)
    : text_engine_(std::move(text_engine)), yg_config_(YGConfigNew()) {
  if (!text_engine_) {
    text_engine_ = std::make_shared<FallbackTextEngine>();
  }
  YGConfigSetPointScaleFactor(yg_config_, 1.0f);

  // Create root surface node (id = kRootNodeId)
  Node& root = ensure_slot(kRootNodeId);
  root.id = kRootNodeId;
  root.kind = NodeKind::Element;
  root.tag = Tag::View;
  root.is_native_view = true;
  root.mounted = true;  // Root view is owned by the host surface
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
}

void Core::set_window_size(NodeId window_id, Size size) {
  if (window_id == kRootNodeId) {
    set_viewport(size);
    return;
  }
  Node* node = get_node(window_id);
  if (!node || node->tag != Tag::Window) return;
  if (node->runtime_window_size.has_value() && *node->runtime_window_size == size) return;
  node->runtime_window_size = size;
  layout_dirty_ = true;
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

void Core::mark_enclosing_text_dirty(NodeId id) {
  NodeId root_text_id = find_enclosing_root_text(id);
  if (root_text_id == kInvalidNodeId) return;
  if (Node* rt = get_node(root_text_id)) {
    rt->text_dirty = true;
    if (rt->yg_node) {
      YGNodeMarkDirty(rt->yg_node);
    }
    layout_dirty_ = true;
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
    auto* ctx = new MeasureContext{this, node.id};
    YGNodeSetContext(node.yg_node, ctx);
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
    auto* ctx = new MeasureContext{this, node.id};
    YGNodeSetContext(node.yg_node, ctx);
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
  auto* ctx = static_cast<MeasureContext*>(YGNodeGetContext(node.yg_node));
  delete ctx;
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
  auto* ctx = static_cast<MeasureContext*>(YGNodeGetContext(yg_node));
  if (!ctx || !ctx->core) {
    out_w = 0.0f;
    out_h = 0.0f;
    return;
  }
  Core* core = ctx->core;
  Node* node = core->get_node(ctx->id);
  if (!node) {
    out_w = 0.0f;
    out_h = 0.0f;
    return;
  }
  if (node->text_dirty) {
    core->rebuild_root_text(*node);
  }

  Points max_w = 0.0f;
  auto mode = static_cast<YGMeasureMode>(width_mode);
  if (mode == YGMeasureModeExactly || mode == YGMeasureModeAtMost) {
    if (std::isfinite(width) && width > 0.0f) {
      max_w = width;
    }
  }

  Size measured = core->text_engine_->measure(node->cached_attributed_text, max_w);
  out_w = (mode == YGMeasureModeExactly && std::isfinite(width)) ? width : measured.width;
  out_h = measured.height;
}

void Core::measure_input_node(const YGNode* yg_node,
                              float width,
                              int width_mode,
                              float height,
                              int height_mode,
                              float& out_w,
                              float& out_h) {
  auto* ctx = static_cast<MeasureContext*>(YGNodeGetContext(yg_node));
  Points font_size = 16.0f;
  Points pad_v = 16.0f;
  if (ctx && ctx->core) {
    if (const Node* node = ctx->core->get_node(ctx->id)) {
      font_size = node->input_props.font_size;
      float pt = node->style.padding.top.value_or(8.0f);
      float pb = node->style.padding.bottom.value_or(8.0f);
      pad_v = pt + pb;
    }
  }
  Points intrinsic_h = std::ceil(font_size * 1.4f + pad_v);
  auto wmode = static_cast<YGMeasureMode>(width_mode);
  auto hmode = static_cast<YGMeasureMode>(height_mode);

  out_w = (wmode == YGMeasureModeExactly && std::isfinite(width)) ? width : 160.0f;
  out_h = (hmode == YGMeasureModeExactly && std::isfinite(height)) ? height : intrinsic_h;
}

void Core::sync_yoga_style(Node& node) {
  if (!node.yg_node) return;
  YGNodeRef yg = node.yg_node;
  const Style& s = node.style;

  // Overlay and secondary Window nodes occupy zero flow space inside their parent.
  if (node.tag == Tag::Overlay || (node.tag == Tag::Window && !node.window_props.is_primary)) {
    YGNodeStyleSetPositionType(yg, YGPositionTypeAbsolute);
    YGNodeStyleSetWidth(yg, 0.0f);
    YGNodeStyleSetHeight(yg, 0.0f);
  } else if (node.tag == Tag::Window && node.window_props.is_primary) {
    YGNodeStyleSetPositionType(yg, YGPositionTypeRelative);
    YGNodeStyleSetFlex(yg, 1.0f);
  } else {
    YGNodeStyleSetPositionType(yg, YGPositionTypeRelative);
    if (s.flex.has_value()) {
      YGNodeStyleSetFlex(yg, *s.flex);
    } else {
      YGNodeStyleSetFlex(yg, YGUndefined);
      YGNodeStyleSetFlexGrow(yg, s.flex_grow.value_or(YGUndefined));
      YGNodeStyleSetFlexShrink(yg, s.flex_shrink.value_or(YGUndefined));
    }

    YGNodeStyleSetAlignSelf(yg, to_yg(s.align_self));

    if (node.id != kRootNodeId) {
      apply_dimension(
          yg, s.width, YGNodeStyleSetWidth, YGNodeStyleSetWidthPercent, YGNodeStyleSetWidthAuto);
      apply_dimension(
          yg, s.height, YGNodeStyleSetHeight, YGNodeStyleSetHeightPercent, YGNodeStyleSetHeightAuto);
    }
    apply_dimension(
        yg, s.min_width, YGNodeStyleSetMinWidth, YGNodeStyleSetMinWidthPercent, nullptr);
    apply_dimension(
        yg, s.max_width, YGNodeStyleSetMaxWidth, YGNodeStyleSetMaxWidthPercent, nullptr);
    apply_dimension(
        yg, s.min_height, YGNodeStyleSetMinHeight, YGNodeStyleSetMinHeightPercent, nullptr);
    apply_dimension(
        yg, s.max_height, YGNodeStyleSetMaxHeight, YGNodeStyleSetMaxHeightPercent, nullptr);

    apply_edges(yg, s.margin, YGNodeStyleSetMargin);
  }

  if (s.view.border_width > 0.0f) {
    YGNodeStyleSetBorder(yg, YGEdgeAll, s.view.border_width);
  } else {
    YGNodeStyleSetBorder(yg, YGEdgeAll, YGUndefined);
  }

  // Container layout props: for detached-root containers (Scroll, Overlay, Window), apply to content_yg_node.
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
  apply_edges(container, s.padding, YGNodeStyleSetPadding);

  if (node.content_yg_node != nullptr) {
    apply_edges(yg, Edges{}, YGNodeStyleSetPadding);
    if (node.tag == Tag::Scroll && node.scroll_config.horizontal) {
      YGNodeStyleSetFlexDirection(
          node.content_yg_node,
          s.flex_direction == FlexDirection::Column ? YGFlexDirectionRow : to_yg(s.flex_direction));
    }
  }
}

void Core::collect_text_spans(NodeId id,
                              const TextStyle& inherited,
                              std::vector<TextSpan>& out) const {
  const Node* node = get_node(id);
  if (!node) return;

  if (node->kind == NodeKind::TextFragment) {
    if (!node->text_content.empty()) {
      if (!out.empty() && out.back().style == inherited) {
        out.back().text += node->text_content;
      } else {
        out.push_back(TextSpan{node->text_content, inherited});
      }
    }
    return;
  }

  TextStyle current = inherited;
  if (node->style.color.has_value()) current.color = *node->style.color;
  if (node->style.font_size.has_value()) current.font_size = *node->style.font_size;
  if (node->style.font_weight.has_value()) current.font_weight = *node->style.font_weight;
  if (node->style.line_height.has_value()) current.line_height = *node->style.line_height;
  if (node->style.text_align.has_value()) current.text_align = *node->style.text_align;
  if (node->style.font_family.has_value()) current.font_family = *node->style.font_family;

  for (NodeId child_id : node->children) {
    collect_text_spans(child_id, current, out);
  }
}

void Core::rebuild_root_text(Node& root_text) {
  AttributedText attr;
  TextStyle base;
  if (root_text.style.color.has_value()) base.color = *root_text.style.color;
  if (root_text.style.font_size.has_value()) base.font_size = *root_text.style.font_size;
  if (root_text.style.font_weight.has_value()) base.font_weight = *root_text.style.font_weight;
  if (root_text.style.line_height.has_value()) base.line_height = *root_text.style.line_height;
  if (root_text.style.text_align.has_value()) base.text_align = *root_text.style.text_align;
  if (root_text.style.font_family.has_value()) base.font_family = *root_text.style.font_family;

  attr.align = base.text_align;
  for (NodeId child_id : root_text.children) {
    collect_text_spans(child_id, base, attr.spans);
  }
  root_text.cached_attributed_text = std::move(attr);
  root_text.text_dirty = false;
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
    node.text_dirty = (create->tag == Tag::Text);
    node.input_props_dirty = (create->tag == Tag::Input);
    node.scroll_config_dirty = (create->tag == Tag::Scroll);
    node.overlay_props_dirty = (create->tag == Tag::Overlay);
    node.window_props_dirty = (create->tag == Tag::Window);
    node.native_props_dirty = (create->tag == Tag::Native);
    attach_yoga_node(node);
    layout_dirty_ = true;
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

  if (const auto* set_style = std::get_if<OpSetStyle>(&op)) {
    Node* node = get_node(set_style->id);
    if (!node) return;
    if (node->style == set_style->style) return;
    node->style = set_style->style;
    node->style_dirty = true;
    if (node->tag == Tag::Input) {
      if (node->style.color.has_value()) node->input_props.color = *node->style.color;
      if (node->style.font_size.has_value()) node->input_props.font_size = *node->style.font_size;
      if (node->style.font_weight.has_value()) {
        node->input_props.font_weight = *node->style.font_weight;
      }
      node->input_props.padding = node->style.padding;
      node->input_props_dirty = true;
      if (node->yg_node) YGNodeMarkDirty(node->yg_node);
    }
    if (node->yg_node) {
      sync_yoga_style(*node);
      layout_dirty_ = true;
    }
    if (node->kind == NodeKind::Element && node->tag == Tag::Text) {
      mark_enclosing_text_dirty(node->id);
    }
    return;
  }

  if (const auto* set_text = std::get_if<OpSetText>(&op)) {
    Node* node = get_node(set_text->id);
    if (!node || node->kind != NodeKind::TextFragment) return;
    if (node->text_content == set_text->text) return;
    node->text_content = set_text->text;
    mark_enclosing_text_dirty(node->id);
    return;
  }

  if (const auto* set_mask = std::get_if<OpSetEventMask>(&op)) {
    Node* node = get_node(set_mask->id);
    if (!node) return;
    if (node->event_mask == set_mask->mask) return;
    node->event_mask = set_mask->mask;
    node->event_mask_dirty = true;
    return;
  }

  if (const auto* sc = std::get_if<OpSetScrollConfig>(&op)) {
    Node* node = get_node(sc->id);
    if (!node || node->tag != Tag::Scroll) return;
    if (node->scroll_config == sc->config) return;
    node->scroll_config = sc->config;
    node->scroll_config_dirty = true;
    sync_yoga_style(*node);
    layout_dirty_ = true;
    return;
  }

  if (const auto* ip = std::get_if<OpSetInputProps>(&op)) {
    Node* node = get_node(ip->id);
    if (!node || node->tag != Tag::Input) return;
    InputProps merged = ip->props;
    // Keep text styling synced from node->style when style has explicit overrides
    if (node->style.color.has_value()) merged.color = *node->style.color;
    if (node->style.font_size.has_value()) merged.font_size = *node->style.font_size;
    if (node->style.font_weight.has_value()) merged.font_weight = *node->style.font_weight;
    merged.padding = node->style.padding;
    if (node->input_props == merged) return;
    node->input_props = std::move(merged);
    node->input_props_dirty = true;
    if (node->yg_node) YGNodeMarkDirty(node->yg_node);
    layout_dirty_ = true;
    return;
  }

  if (const auto* img = std::get_if<OpSetImageProps>(&op)) {
    Node* node = get_node(img->id);
    if (!node || node->tag != Tag::Image) return;
    if (node->image_props == img->props) return;
    node->image_props = img->props;
    node->image_props_dirty = true;
    return;
  }

  if (const auto* ov = std::get_if<OpSetOverlayProps>(&op)) {
    Node* node = get_node(ov->id);
    if (!node || node->tag != Tag::Overlay) return;
    if (node->overlay_props == ov->props) return;
    node->overlay_props = ov->props;
    node->overlay_props_dirty = true;
    return;
  }

  if (const auto* win = std::get_if<OpSetWindowProps>(&op)) {
    Node* node = get_node(win->id);
    if (!node || node->tag != Tag::Window) return;
    if (node->window_props == win->props) return;
    node->window_props = win->props;
    node->window_props_dirty = true;
    sync_yoga_style(*node);
    layout_dirty_ = true;
    return;
  }

  if (const auto* nat = std::get_if<OpSetNativeProps>(&op)) {
    Node* node = get_node(nat->id);
    if (!node || node->tag != Tag::Native) return;
    if (node->native_props == nat->props) return;
    node->native_props = nat->props;
    node->native_props_dirty = true;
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
        if (old_parent->tag == Tag::Text) {
          mark_enclosing_text_dirty(old_parent->id);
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
      mark_enclosing_text_dirty(parent->id);
    } else if (YGNode* container = child_yoga_container(*parent); container && child->yg_node) {
      size_t yg_idx = 0;
      for (size_t i = 0; i < insert_idx; ++i) {
        if (const Node* sib = get_node(parent->children[i]); sib && sib->yg_node) {
          ++yg_idx;
        }
      }
      YGNodeInsertChild(container, child->yg_node, yg_idx);
      parent->children_dirty = true;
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
      mark_enclosing_text_dirty(parent->id);
    }
    if (child->mounted && parent->mounted) {
      pending_removals_.push_back(PendingRemoval{parent->id, child->id});
      std::erase(parent->mounted_children, child->id);
    }
    parent->children_dirty = true;
    return;
  }

  if (const auto* destroy = std::get_if<OpDestroyNode>(&op)) {
    Node* node = get_node(destroy->id);
    if (!node || destroy->id == kRootNodeId) return;

    if (node->parent != kInvalidNodeId) {
      if (Node* parent = get_node(node->parent)) {
        std::erase(parent->children, node->id);
        if (YGNode* container = child_yoga_container(*parent); container && node->yg_node) {
          YGNodeRemoveChild(container, node->yg_node);
          layout_dirty_ = true;
        }
        if (parent->tag == Tag::Text || is_inside_text(parent->id)) {
          mark_enclosing_text_dirty(parent->id);
        }
        if (node->mounted && parent->mounted) {
          pending_removals_.push_back(PendingRemoval{parent->id, node->id});
          std::erase(parent->mounted_children, node->id);
        }
      }
    }

    if (node->mounted && node->is_native_view) {
      pending_destroys_.push_back(node->id);
    }
    detach_yoga_node(*node);
    slots_[destroy->id].reset();
    return;
  }

  if (const auto* title = std::get_if<OpSetWindowTitle>(&op)) {
    pending_window_title_ = title->title;
    return;
  }

  if (const auto* anim = std::get_if<OpAnimation>(&op)) {
    pending_anim_ops_.push_back(anim->anim);
    return;
  }
}

void Core::layout_detached_subtrees_recursive(NodeId id, Size active_viewport) {
  Node* node = get_node(id);
  if (!node || !node->is_native_view) return;

  Size child_viewport = active_viewport;

  if (node->tag == Tag::Scroll && node->yg_node && node->content_yg_node) {
    float vw = YGNodeLayoutGetWidth(node->yg_node);
    float vh = YGNodeLayoutGetHeight(node->yg_node);
    if (node->scroll_config.horizontal) {
      YGNodeStyleSetWidth(node->content_yg_node, YGUndefined);
      YGNodeStyleSetHeight(node->content_yg_node, vh);
      YGNodeCalculateLayout(node->content_yg_node, YGUndefined, vh, YGDirectionLTR);
    } else {
      YGNodeStyleSetWidth(node->content_yg_node, vw);
      YGNodeStyleSetHeight(node->content_yg_node, YGUndefined);
      YGNodeCalculateLayout(node->content_yg_node, vw, YGUndefined, YGDirectionLTR);
    }
  } else if (node->tag == Tag::Overlay && node->content_yg_node) {
    YGNodeStyleSetWidth(node->content_yg_node, active_viewport.width);
    YGNodeStyleSetHeight(node->content_yg_node, active_viewport.height);
    YGNodeCalculateLayout(
        node->content_yg_node, active_viewport.width, active_viewport.height, YGDirectionLTR);
  } else if (node->tag == Tag::Window && node->content_yg_node) {
    Size win_sz = active_viewport;
    if (!node->window_props.is_primary) {
      win_sz = node->runtime_window_size.value_or(
          Size{node->window_props.width, node->window_props.height});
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

void Core::sync_mount_recursive(NodeId id, MountBatch& batch) {
  Node* node = get_node(id);
  if (!node || !node->is_native_view) return;

  // 1. Create view if not yet mounted
  if (!node->mounted) {
    batch.items.push_back(MountCreateView{node->id, to_view_kind(node->tag)});
    node->mounted = true;
    if (node->style.view != ViewStyle{}) {
      node->style_dirty = true;
    }
    if (!node->event_mask.empty()) {
      node->event_mask_dirty = true;
    }
    if (node->tag == Tag::Scroll) {
      node->scroll_config_dirty = true;
    }
    if (node->tag == Tag::Input) {
      node->input_props_dirty = true;
    }
    if (node->tag == Tag::Image && !node->image_props.source.empty()) {
      node->image_props_dirty = true;
    }
    if (node->tag == Tag::Overlay) {
      node->overlay_props_dirty = true;
    }
    if (node->tag == Tag::Window) {
      node->window_props_dirty = true;
    }
    if (node->tag == Tag::Native && !node->native_props.component.empty()) {
      node->native_props_dirty = true;
    }
  }

  // 2. Style diff
  if (node->style_dirty) {
    node->style_dirty = false;
    if (node->style.view != node->last_view_style) {
      node->last_view_style = node->style.view;
      batch.items.push_back(MountSetViewStyle{node->id, node->style.view});
    }
  }

  // 3. Event mask diff
  if (node->event_mask_dirty) {
    node->event_mask_dirty = false;
    if (node->event_mask != node->last_event_mask) {
      node->last_event_mask = node->event_mask;
      batch.items.push_back(MountSetEventMask{node->id, node->event_mask});
    }
  }

  // 4. Frame diff
  if (node->yg_node && node->id != kRootNodeId) {
    Bounds frame;
    if ((node->tag == Tag::Overlay || node->tag == Tag::Window) && node->content_yg_node) {
      frame = Bounds{
          0.0f,
          0.0f,
          YGNodeLayoutGetWidth(node->content_yg_node),
          YGNodeLayoutGetHeight(node->content_yg_node),
      };
    } else {
      frame = Bounds{
          YGNodeLayoutGetLeft(node->yg_node),
          YGNodeLayoutGetTop(node->yg_node),
          YGNodeLayoutGetWidth(node->yg_node),
          YGNodeLayoutGetHeight(node->yg_node),
      };
    }
    if (!node->has_last_frame || !node->last_frame.approx_equal(frame)) {
      node->last_frame = frame;
      node->has_last_frame = true;
      batch.items.push_back(MountSetFrame{node->id, frame});
    }
  }

  // 5. Element-specific diffs
  if (node->tag == Tag::Scroll) {
    if (node->scroll_config_dirty) {
      node->scroll_config_dirty = false;
      if (node->scroll_config != node->last_scroll_config || !node->has_last_scroll_content_size) {
        node->last_scroll_config = node->scroll_config;
        batch.items.push_back(MountSetScrollConfig{node->id, node->scroll_config});
      }
    }
    if (node->content_yg_node) {
      Size content_sz{
          YGNodeLayoutGetWidth(node->content_yg_node),
          YGNodeLayoutGetHeight(node->content_yg_node),
      };
      if (!node->has_last_scroll_content_size ||
          std::fabs(node->last_scroll_content_size.width - content_sz.width) > 0.01f ||
          std::fabs(node->last_scroll_content_size.height - content_sz.height) > 0.01f) {
        node->last_scroll_content_size = content_sz;
        node->has_last_scroll_content_size = true;
        batch.items.push_back(MountSetScrollContentSize{node->id, content_sz});
      }
    }
  } else if (node->tag == Tag::Input) {
    if (node->input_props_dirty) {
      node->input_props_dirty = false;
      if (!node->has_last_input_props || node->input_props != node->last_input_props) {
        node->last_input_props = node->input_props;
        node->has_last_input_props = true;
        batch.items.push_back(MountSetInputProps{node->id, node->input_props});
      }
    }
    return;  // Input is a leaf native widget
  } else if (node->tag == Tag::Image) {
    if (node->image_props_dirty) {
      node->image_props_dirty = false;
      if (!node->has_last_image_props || node->image_props != node->last_image_props) {
        node->last_image_props = node->image_props;
        node->has_last_image_props = true;
        batch.items.push_back(MountSetImageProps{node->id, node->image_props});
      }
    }
    return;  // Image is a leaf native widget
  } else if (node->tag == Tag::Native) {
    if (node->native_props_dirty) {
      node->native_props_dirty = false;
      if (!node->has_last_native_props || node->native_props != node->last_native_props) {
        node->last_native_props = node->native_props;
        node->has_last_native_props = true;
        batch.items.push_back(MountSetNativeProps{node->id, node->native_props});
      }
    }
    return;  // Native widget is hosted by platform factory
  } else if (node->tag == Tag::Overlay) {
    if (node->overlay_props_dirty) {
      node->overlay_props_dirty = false;
      if (!node->has_last_overlay_props || node->overlay_props != node->last_overlay_props) {
        node->last_overlay_props = node->overlay_props;
        node->has_last_overlay_props = true;
        batch.items.push_back(MountSetOverlayProps{node->id, node->overlay_props});
      }
    }
  } else if (node->tag == Tag::Window) {
    if (node->window_props_dirty) {
      node->window_props_dirty = false;
      if (!node->has_last_window_props || node->window_props != node->last_window_props) {
        node->last_window_props = node->window_props;
        node->has_last_window_props = true;
        batch.items.push_back(MountSetWindowProps{node->id, node->window_props});
      }
    }
  } else if (node->tag == Tag::Text) {
    if (node->text_dirty) {
      rebuild_root_text(*node);
    }
    Points w = node->yg_node ? YGNodeLayoutGetWidth(node->yg_node) : 0.0f;
    Points h = node->yg_node ? YGNodeLayoutGetHeight(node->yg_node) : 0.0f;
    auto prepared = text_engine_->layout(node->cached_attributed_text, w, h);
    if (!node->last_prepared_text || !(*node->last_prepared_text == *prepared)) {
      node->last_prepared_text = prepared;
      batch.items.push_back(MountSetTextLayout{node->id, std::move(prepared)});
    }
    return;
  }

  // 6. Recurse into native view children and reconcile native child order
  std::vector<NodeId> desired_native_children;
  desired_native_children.reserve(node->children.size());
  for (NodeId child_id : node->children) {
    Node* child = get_node(child_id);
    if (!child || !child->is_native_view) continue;
    desired_native_children.push_back(child_id);
    sync_mount_recursive(child_id, batch);
  }

  if (node->mounted_children != desired_native_children) {
    for (NodeId old_id : node->mounted_children) {
      if (std::find(desired_native_children.begin(), desired_native_children.end(), old_id) ==
          desired_native_children.end()) {
        batch.items.push_back(MountRemoveView{node->id, old_id});
      }
    }
    std::vector<NodeId> cur;
    for (NodeId old_id : node->mounted_children) {
      if (std::find(desired_native_children.begin(), desired_native_children.end(), old_id) !=
          desired_native_children.end()) {
        cur.push_back(old_id);
      }
    }
    for (uint32_t i = 0; i < desired_native_children.size(); ++i) {
      NodeId target = desired_native_children[i];
      if (i < cur.size() && cur[i] == target) {
        continue;
      }
      auto it = std::find(cur.begin(), cur.end(), target);
      if (it != cur.end()) {
        cur.erase(it);
      }
      cur.insert(cur.begin() + static_cast<ptrdiff_t>(i), target);
      batch.items.push_back(MountInsertView{node->id, target, i});
    }
    node->mounted_children = std::move(desired_native_children);
  }
  node->children_dirty = false;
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

  for (auto& slot : slots_) {
    if (slot.has_value() && slot->is_native_view && slot->tag == Tag::Text && slot->text_dirty) {
      rebuild_root_text(*slot);
      if (slot->yg_node) {
        YGNodeMarkDirty(slot->yg_node);
      }
      layout_dirty_ = true;
    }
  }

  if (layout_dirty_) {
    if (Node* root = get_node(kRootNodeId); root && root->yg_node) {
      YGNodeCalculateLayout(root->yg_node, viewport_.width, viewport_.height, YGDirectionLTR);
      layout_detached_subtrees_recursive(kRootNodeId, viewport_);
    }
    layout_dirty_ = false;
  }

  sync_mount_recursive(kRootNodeId, batch);

  for (auto& aop : pending_anim_ops_) {
    batch.items.push_back(MountAnimOp{std::move(aop)});
  }
  pending_anim_ops_.clear();

  return batch;
}

std::optional<Bounds> Core::node_frame(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || !node->has_last_frame) return std::nullopt;
  return node->last_frame;
}

std::optional<Size> Core::node_scroll_content_size(NodeId id) const noexcept {
  const Node* node = get_node(id);
  if (!node || !node->has_last_scroll_content_size) return std::nullopt;
  return node->last_scroll_content_size;
}

std::optional<std::string> Core::node_plain_text(NodeId id) const {
  const Node* node = get_node(id);
  if (!node) return std::nullopt;
  if (node->kind == NodeKind::TextFragment) return node->text_content;
  if (node->tag == Tag::Text) return node->cached_attributed_text.plain_text();
  return std::nullopt;
}

bool Core::node_exists(NodeId id) const noexcept {
  return get_node(id) != nullptr;
}

}  // namespace cppsh
