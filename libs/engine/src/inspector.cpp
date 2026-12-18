#include "cppsh/engine/inspector.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <sstream>

namespace cppsh {

namespace {

const char* tag_name(Tag tag) noexcept {
  switch (tag) {
    case Tag::View:
      return "view";
    case Tag::Text:
      return "text";
    case Tag::Scroll:
      return "scroll";
    case Tag::Input:
      return "input";
    case Tag::Image:
      return "image";
    case Tag::Overlay:
      return "overlay";
    case Tag::Window:
      return "window";
    case Tag::Native:
      return "native";
    case Tag::Icon:
      return "icon";
    case Tag::Selectable:
      return "selectable";
  }
  return "unknown";
}

std::string json_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  return out;
}

std::string color_to_css(Color c) {
  auto ch = [](float v) {
    return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
  };
  char buf[40];
  if (c.a >= 0.999f) {
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", ch(c.r), ch(c.g), ch(c.b));
  } else {
    std::snprintf(buf, sizeof(buf), "rgba(%d, %d, %d, %.3g)", ch(c.r), ch(c.g), ch(c.b), c.a);
  }
  return buf;
}

const char* flex_dir_name(FlexDirection d) noexcept {
  switch (d) {
    case FlexDirection::Row:
      return "row";
    case FlexDirection::Column:
      return "column";
    case FlexDirection::RowReverse:
      return "row-reverse";
    case FlexDirection::ColumnReverse:
      return "column-reverse";
  }
  return "column";
}

void write_opt_num(std::ostringstream& os, std::string_view key, std::optional<float> v,
                   bool& first) {
  if (!v) return;
  if (!first) os << ',';
  first = false;
  os << '"' << key << "\":" << *v;
}

void write_dimension(std::ostringstream& os, std::string_view key, Dimension d, bool& first) {
  if (d.unit == Dimension::Unit::Undefined) return;
  if (!first) os << ',';
  first = false;
  os << '"' << key << "\":";
  if (d.unit == Dimension::Unit::Auto)
    os << "\"auto\"";
  else if (d.unit == Dimension::Unit::Percent)
    os << d.value << "%";
  else
    os << d.value;
}

void write_edges(std::ostringstream& os, std::string_view name, const Edges& e, bool& first) {
  if (!e.top && !e.right && !e.bottom && !e.left) return;
  if (!first) os << ',';
  first = false;
  os << '"' << name << "\":{";
  bool ef = true;
  if (e.top) {
    os << "\"top\":" << *e.top;
    ef = false;
  }
  if (e.right) {
    if (!ef) os << ',';
    os << "\"right\":" << *e.right;
    ef = false;
  }
  if (e.bottom) {
    if (!ef) os << ',';
    os << "\"bottom\":" << *e.bottom;
    ef = false;
  }
  if (e.left) {
    if (!ef) os << ',';
    os << "\"left\":" << *e.left;
  }
  os << '}';
}

NodeId hit_test_node(const InspectionSnapshot& snap, NodeId id, float x, float y) {
  const auto* n = snap.find(id);
  if (!n || n->style.view.pointer_events_none) return kInvalidNodeId;
  const auto& f = n->viewport_frame;
  if (f.width <= 0.0f || f.height <= 0.0f || x < f.x || y < f.y || x >= f.x + f.width ||
      y >= f.y + f.height) {
    return kInvalidNodeId;
  }
  // Children later in paint order (or higher z_index) sit on top of earlier siblings.
  std::vector<NodeId> kids = n->children;
  std::stable_sort(kids.begin(), kids.end(), [&](NodeId a, NodeId b) {
    const auto* na = snap.find(a);
    const auto* nb = snap.find(b);
    return (na ? na->style.z_index : 0) < (nb ? nb->style.z_index : 0);
  });
  for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
    if (NodeId hit = hit_test_node(snap, *it, x, y); hit != kInvalidNodeId) return hit;
  }
  return id;
}

}  // namespace

const InspectedNode* InspectionSnapshot::find(NodeId id) const noexcept {
  auto it = by_id.find(id);
  return it == by_id.end() ? nullptr : &nodes[it->second];
}

NodeId InspectionSnapshot::hit_test(float x, float y) const noexcept {
  if (nodes.empty()) return kInvalidNodeId;
  return hit_test_node(*this, root_id, x, y);
}

std::string InspectionSnapshot::to_json() const {
  std::ostringstream os;
  os << "{\"commitId\":" << commit_id << ",\"rootId\":" << root_id
     << ",\"focusedId\":" << focused_id << ",\"nodes\":[";
  for (size_t i = 0; i < nodes.size(); ++i) {
    const auto& n = nodes[i];
    if (i > 0) os << ',';
    os << "{\"id\":" << n.id << ",\"parent\":" << n.parent << ",\"tag\":\"" << tag_name(n.tag)
       << "\"";
    if (n.test_id) os << ",\"testID\":\"" << json_escape(*n.test_id) << "\"";
    if (n.text && !n.text->empty()) os << ",\"text\":\"" << json_escape(*n.text) << "\"";
    if (n.placeholder) os << ",\"placeholder\":\"" << json_escape(*n.placeholder) << "\"";
    os << ",\"frame\":{" << "\"x\":" << n.frame.x << ",\"y\":" << n.frame.y
       << ",\"width\":" << n.frame.width << ",\"height\":" << n.frame.height << "}";
    os << ",\"viewportFrame\":{" << "\"x\":" << n.viewport_frame.x
       << ",\"y\":" << n.viewport_frame.y << ",\"width\":" << n.viewport_frame.width
       << ",\"height\":" << n.viewport_frame.height << "}";
    os << ",\"focused\":" << (n.focused ? "true" : "false")
       << ",\"disabled\":" << (n.disabled ? "true" : "false");
    if (n.scrollable) {
      os << ",\"scroll\":{\"offsetX\":" << n.scroll_offset.x << ",\"offsetY\":" << n.scroll_offset.y
         << ",\"contentWidth\":" << n.scroll_content_size.width
         << ",\"contentHeight\":" << n.scroll_content_size.height << "}";
    }
    bool first = true;
    os << ",\"style\":{";
    write_dimension(os, "width", n.style.width, first);
    write_dimension(os, "height", n.style.height, first);
    write_dimension(os, "minWidth", n.style.min_width, first);
    write_dimension(os, "maxWidth", n.style.max_width, first);
    write_dimension(os, "minHeight", n.style.min_height, first);
    write_dimension(os, "maxHeight", n.style.max_height, first);
    write_opt_num(os, "flex", n.style.flex, first);
    write_opt_num(os, "flexGrow", n.style.flex_grow, first);
    write_opt_num(os, "flexShrink", n.style.flex_shrink, first);
    if (!first) os << ',';
    first = false;
    os << "\"flexDirection\":\"" << flex_dir_name(n.style.flex_direction) << "\"";
    write_opt_num(os, "gap", n.style.gap, first);
    write_edges(os, "padding", n.style.padding, first);
    write_edges(os, "margin", n.style.margin, first);
    const auto& bw = n.style.view.border_widths;
    if (bw.top > 0 || bw.right > 0 || bw.bottom > 0 || bw.left > 0) {
      if (!first) os << ',';
      first = false;
      os << "\"borderWidth\":{" << "\"top\":" << bw.top << ",\"right\":" << bw.right
         << ",\"bottom\":" << bw.bottom << ",\"left\":" << bw.left << "}";
    }
    if (!n.style.view.background_color.is_transparent()) {
      if (!first) os << ',';
      first = false;
      os << "\"backgroundColor\":\"" << color_to_css(n.style.view.background_color) << "\"";
    }
    if (n.style.color) {
      if (!first) os << ',';
      first = false;
      os << "\"color\":\"" << color_to_css(*n.style.color) << "\"";
    }
    write_opt_num(os, "fontSize", n.style.font_size, first);
    if (n.style.font_weight) {
      if (!first) os << ',';
      first = false;
      os << "\"fontWeight\":" << static_cast<int>(*n.style.font_weight);
    }
    if (n.style.font_family) {
      if (!first) os << ',';
      first = false;
      os << "\"fontFamily\":\"" << json_escape(*n.style.font_family) << "\"";
    }
    if (n.style.view.opacity < 0.999f) write_opt_num(os, "opacity", n.style.view.opacity, first);
    if (n.style.z_index != 0)
      write_opt_num(os, "zIndex", static_cast<float>(n.style.z_index), first);
    os << "},\"children\":[";
    for (size_t c = 0; c < n.children.size(); ++c) {
      if (c > 0) os << ',';
      os << n.children[c];
    }
    os << "]}";
  }
  os << "]}";
  return os.str();
}

std::shared_ptr<const InspectionSnapshot> build_inspection_snapshot(const Core& core,
                                                                    const JsRuntime& js,
                                                                    uint64_t commit_id) {
  auto snap = std::make_shared<InspectionSnapshot>();
  snap->commit_id = commit_id;
  snap->focused_id = js.focused_node();

  std::function<void(NodeId, NodeId)> visit = [&](NodeId id, NodeId parent) {
    if (!core.node_exists(id)) return;
    InspectedNode in;
    in.id = id;
    in.parent = parent;
    in.tag = js.node_tag(id);
    in.test_id = js.node_test_id(id);
    in.placeholder = js.node_placeholder(id);
    if (auto txt = core.node_plain_text(id); txt.has_value() && !txt->empty()) in.text = *txt;
    if (auto f = core.node_frame(id)) in.frame = *f;
    if (auto m = core.node_measure(id)) {
      in.viewport_frame =
          Bounds{m->page_position.x, m->page_position.y, m->bounds.width, m->bounds.height};
    } else if (id == kRootNodeId) {
      Size vp = core.viewport();
      in.frame = Bounds{0.0f, 0.0f, vp.width, vp.height};
      in.viewport_frame = in.frame;
    }
    if (const Style* st = core.node_style(id)) in.style = *st;
    in.focused = snap->focused_id == id;
    in.disabled = core.is_node_disabled(id);
    if (auto sc = core.node_scroll_metrics(id)) {
      in.scrollable = true;
      in.scroll_offset = Point{sc->x, sc->y};
      in.scroll_content_size = Size{sc->content_width, sc->content_height};
    }
    const size_t self_idx = snap->nodes.size();
    snap->by_id[id] = self_idx;
    snap->nodes.push_back(std::move(in));

    for (NodeId cid : js.child_nodes(id)) {
      snap->nodes[self_idx].children.push_back(cid);
      visit(cid, id);
    }
  };
  visit(kRootNodeId, kInvalidNodeId);
  return snap;
}

}  // namespace cppsh
