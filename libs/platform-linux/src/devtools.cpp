#include "cppsh/platform/linux/devtools.hpp"

#include <cairo.h>

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_set>

#include "cppsh/engine/engine.hpp"

namespace cppsh::linux_platform {

namespace {

constexpr double kPanelWidth = 340.0;

const char* kDevToolsCss = R"css(
.cppsh-devtools-panel {
  background-color: #161b22;
  color: #c9d1d9;
  border-left: 1px solid #30363d;
  font-size: 12px;
}
.cppsh-devtools-header {
  background-color: #0d1117;
  border-bottom: 1px solid #30363d;
  padding: 6px 8px;
}
.cppsh-devtools-title {
  color: #f0f6fc;
  font-weight: bold;
}
.cppsh-devtools-tree {
  background-color: #161b22;
  color: #c9d1d9;
}
.cppsh-devtools-details {
  background-color: #0d1117;
  color: #adbac7;
  font-family: monospace;
  font-size: 11px;
}
.cppsh-devtools-pick:checked {
  background-color: #1f6feb;
  color: #ffffff;
}
.cppsh-devtools-twisty {
  min-width: 16px;
  min-height: 16px;
  padding: 0;
  border: none;
  background: transparent;
  color: #8b949e;
}
)css";

std::string css_color(Color c) {
  auto ch = [](float v) {
    return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
  };
  char buf[48];
  if (c.a >= 0.999f) {
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", ch(c.r), ch(c.g), ch(c.b));
  } else {
    std::snprintf(buf, sizeof(buf), "rgba(%d, %d, %d, %.3g)", ch(c.r), ch(c.g), ch(c.b), c.a);
  }
  return buf;
}

const char* tag_label(Tag tag) noexcept {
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

std::string node_label(const InspectedNode& n) {
  std::string s = tag_label(n.tag);
  if (n.test_id && !n.test_id->empty()) s += "#" + *n.test_id;
  char dims[48];
  std::snprintf(dims, sizeof(dims), "  %.0f×%.0f", n.frame.width, n.frame.height);
  s += dims;
  if (n.focused) s += " [focused]";
  return s;
}

std::string format_details(const InspectedNode& n) {
  std::string out;
  auto line = [&](std::string_view k, std::string_view v) {
    out += k;
    out += ": ";
    out += v;
    out += "\n";
  };
  out += "<" + node_label(n) + ">\n\n";
  if (n.test_id) line("testID", *n.test_id);
  if (n.text && !n.text->empty()) line("text", *n.text);
  if (n.placeholder) line("placeholder", *n.placeholder);
  line("focused", n.focused ? "true" : "false");
  line("disabled", n.disabled ? "true" : "false");
  if (n.style.view.pointer_events_none) line("pointerEvents", "none");

  char buf[160];
  std::snprintf(buf, sizeof(buf), "%.1f, %.1f  (%.1f × %.1f)", n.viewport_frame.x,
                n.viewport_frame.y, n.viewport_frame.width, n.viewport_frame.height);
  line("viewport", buf);
  std::snprintf(buf, sizeof(buf), "%.1f, %.1f  (%.1f × %.1f)", n.frame.x, n.frame.y, n.frame.width,
                n.frame.height);
  line("parent frame", buf);

  auto edges = [](const Edges& e) {
    char b[96];
    std::snprintf(b, sizeof(b), "%.1f / %.1f / %.1f / %.1f", e.top.value_or(0.0f),
                  e.right.value_or(0.0f), e.bottom.value_or(0.0f), e.left.value_or(0.0f));
    return std::string(b);
  };
  line("padding (T/R/B/L)", edges(n.style.padding));
  line("margin  (T/R/B/L)", edges(n.style.margin));
  const auto& bw = n.style.view.border_widths;
  std::snprintf(buf, sizeof(buf), "%.1f / %.1f / %.1f / %.1f", bw.top, bw.right, bw.bottom,
                bw.left);
  line("border  (T/R/B/L)", buf);

  if (n.style.gap) line("gap", std::to_string(*n.style.gap));
  if (n.scrollable) {
    std::snprintf(buf, sizeof(buf), "offset %.1f, %.1f  content %.1f × %.1f", n.scroll_offset.x,
                  n.scroll_offset.y, n.scroll_content_size.width, n.scroll_content_size.height);
    line("scroll", buf);
  }
  if (!n.style.view.background_color.is_transparent()) {
    line("background", css_color(n.style.view.background_color));
  }
  if (n.style.color) line("color", css_color(*n.style.color));
  if (n.style.font_size) line("fontSize", std::to_string(*n.style.font_size));
  if (n.style.font_family) line("fontFamily", *n.style.font_family);
  if (n.style.view.opacity < 0.999f) line("opacity", std::to_string(n.style.view.opacity));
  if (n.style.z_index != 0) line("zIndex", std::to_string(n.style.z_index));
  return out;
}

// Minimal GObject row model for the modern GtkColumnView element tree.
struct DevRowClass {
  GObjectClass parent_class;
};

struct DevRow {
  GObject parent_instance;
  guint node_id = kInvalidNodeId;
  guint depth = 0;
  gboolean has_children = FALSE;
  gboolean collapsed = FALSE;
  gchar* label = nullptr;
};

G_DEFINE_FINAL_TYPE(DevRow, dev_row, G_TYPE_OBJECT)

void dev_row_finalize(GObject* obj) {
  auto* self = reinterpret_cast<DevRow*>(obj);
  g_free(self->label);
  G_OBJECT_CLASS(dev_row_parent_class)->finalize(obj);
}

void dev_row_class_init(DevRowClass* klass) {
  G_OBJECT_CLASS(klass)->finalize = dev_row_finalize;
}

void dev_row_init(DevRow*) {}

// Borrows a main-thread GTK widget without extending its lifetime; if the host window destroys
// the overlay hierarchy first, the weak reference becomes null before State::shutdown() runs.
struct WeakWidget {
  GWeakRef ref{};
  bool initialized = false;
  WeakWidget() = default;
  ~WeakWidget() { reset(nullptr); }
  WeakWidget(const WeakWidget&) = delete;
  WeakWidget& operator=(const WeakWidget&) = delete;
  void reset(GtkWidget* w) {
    if (initialized) {
      g_weak_ref_clear(&ref);
      initialized = false;
    }
    if (w) {
      g_weak_ref_init(&ref, w);
      initialized = true;
    }
  }
  GtkWidget* get() {
    if (!initialized) return nullptr;
    gpointer p = g_weak_ref_get(&ref);
    if (!p) return nullptr;
    g_object_unref(p);
    return GTK_WIDGET(p);
  }
};

}  // namespace

struct DevToolsOverlay::Impl {
  GtkWidget* overlay = nullptr;
  GtkWidget* root_view = nullptr;
  Engine* engine = nullptr;

  WeakWidget panel;
  WeakWidget tree_view;
  WeakWidget pick_layer;
  WeakWidget highlight;
  GtkWidget* pick_button = nullptr;
  GListStore* rows = nullptr;
  GtkSingleSelection* selection = nullptr;
  GtkTextBuffer* details_buf = nullptr;
  GtkCssProvider* css = nullptr;

  std::shared_ptr<const InspectionSnapshot> snapshot;
  std::unordered_set<NodeId> collapsed;
  NodeId hover_id = kInvalidNodeId;
  NodeId selected_id = kInvalidNodeId;
  bool open = false;
  bool picking = false;
  bool updating_selection = false;
  bool closed = false;

  Impl(GtkWidget* parent_overlay, GtkWidget* root_w, Engine* eng)
      : overlay(parent_overlay), root_view(root_w), engine(eng) {
    css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, kDevToolsCss);
    if (GdkDisplay* d = gdk_display_get_default()) {
      gtk_style_context_add_provider_for_display(d, GTK_STYLE_PROVIDER(css),
                                                 GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }

    GtkWidget* highlight_w = gtk_drawing_area_new();
    highlight.reset(highlight_w);
    gtk_widget_set_hexpand(highlight_w, TRUE);
    gtk_widget_set_vexpand(highlight_w, TRUE);
    gtk_widget_set_can_target(highlight_w, FALSE);
    gtk_widget_set_visible(highlight_w, FALSE);
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(highlight_w),
        [](GtkDrawingArea*, cairo_t* cr, int w, int h, gpointer data) {
          static_cast<Impl*>(data)->draw_highlight(cr, w, h);
        },
        this, nullptr);

    GtkWidget* pick_layer_w = gtk_drawing_area_new();
    pick_layer.reset(pick_layer_w);
    gtk_widget_set_hexpand(pick_layer_w, TRUE);
    gtk_widget_set_vexpand(pick_layer_w, TRUE);
    gtk_widget_set_can_target(pick_layer_w, FALSE);
    gtk_widget_set_visible(pick_layer_w, FALSE);

    GtkEventController* motion = gtk_event_controller_motion_new();
    g_signal_connect_data(
        motion, "motion",
        G_CALLBACK(+[](GtkEventControllerMotion*, double x, double y, gpointer data) {
          auto* self = static_cast<Impl*>(data);
          if (!self->snapshot || !self->picking) return;
          NodeId hit = self->snapshot->hit_test(static_cast<float>(x), static_cast<float>(y));
          if (hit != self->hover_id) {
            self->hover_id = hit;
            if (auto* hw = self->highlight.get()) gtk_widget_queue_draw(hw);
          }
        }),
        this, nullptr, static_cast<GConnectFlags>(0));
    g_signal_connect_data(motion, "leave",
                          G_CALLBACK(+[](GtkEventControllerMotion*, gpointer data) {
                            auto* self = static_cast<Impl*>(data);
                            self->hover_id = kInvalidNodeId;
                            if (auto* hw = self->highlight.get()) gtk_widget_queue_draw(hw);
                          }),
                          this, nullptr, static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(pick_layer_w, motion);

    GtkGesture* click = gtk_gesture_click_new();
    g_signal_connect_data(
        click, "released",
        G_CALLBACK(+[](GtkGestureClick* gesture, int, double x, double y, gpointer data) {
          auto* self = static_cast<Impl*>(data);
          if (!self->snapshot || !self->picking) return;
          NodeId hit = self->snapshot->hit_test(static_cast<float>(x), static_cast<float>(y));
          if (hit != kInvalidNodeId) {
            self->selected_id = hit;
            self->rebuild_tree();
            self->update_details();
          }
          if (!(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture)) &
                GDK_SHIFT_MASK)) {
            self->set_picking(false);
          }
        }),
        this, nullptr, static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(pick_layer_w, GTK_EVENT_CONTROLLER(click));

    // Right-docked panel
    GtkWidget* panel_w = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    panel.reset(panel_w);
    gtk_widget_add_css_class(panel_w, "cppsh-devtools-panel");
    gtk_widget_set_size_request(panel_w, static_cast<int>(kPanelWidth), -1);
    gtk_widget_set_halign(panel_w, GTK_ALIGN_END);
    gtk_widget_set_valign(panel_w, GTK_ALIGN_FILL);
    gtk_widget_set_visible(panel_w, FALSE);

    GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(header, "cppsh-devtools-header");
    GtkWidget* title = gtk_label_new("cppsh Elements");
    gtk_widget_add_css_class(title, "cppsh-devtools-title");
    gtk_widget_set_hexpand(title, TRUE);
    gtk_widget_set_halign(title, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(header), title);

    pick_button = gtk_toggle_button_new_with_label("Pick");
    gtk_widget_add_css_class(pick_button, "cppsh-devtools-pick");
    g_signal_connect_data(pick_button, "toggled",
                          G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
                            auto* self = static_cast<Impl*>(data);
                            self->set_picking(gtk_toggle_button_get_active(b));
                          }),
                          this, nullptr, static_cast<GConnectFlags>(0));
    gtk_box_append(GTK_BOX(header), pick_button);

    GtkWidget* close_btn = gtk_button_new_with_label("×");
    g_signal_connect_data(close_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                            auto* self = static_cast<Impl*>(data);
                            if (self->engine) self->engine->set_devtools_enabled(false);
                            self->set_open(false);
                          }),
                          this, nullptr, static_cast<GConnectFlags>(0));
    gtk_box_append(GTK_BOX(header), close_btn);
    gtk_box_append(GTK_BOX(panel_w), header);

    rows = static_cast<GListStore*>(g_object_ref_sink(g_list_store_new(dev_row_get_type())));
    selection = static_cast<GtkSingleSelection*>(
        g_object_ref_sink(gtk_single_selection_new(G_LIST_MODEL(rows))));
    GtkWidget* tree_view_w = gtk_column_view_new(GTK_SELECTION_MODEL(selection));
    tree_view.reset(tree_view_w);
    gtk_widget_add_css_class(tree_view_w, "cppsh-devtools-tree");
    gtk_column_view_set_show_column_separators(GTK_COLUMN_VIEW(tree_view_w), FALSE);
    gtk_column_view_set_show_row_separators(GTK_COLUMN_VIEW(tree_view_w), FALSE);
    g_signal_connect_data(
        selection, "notify::selected-item", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
          auto* self = static_cast<Impl*>(data);
          if (self->updating_selection) return;
          auto* row = static_cast<DevRow*>(gtk_single_selection_get_selected_item(self->selection));
          if (row) {
            self->selected_id = static_cast<NodeId>(row->node_id);
            self->update_details();
          }
        }),
        this, nullptr, static_cast<GConnectFlags>(0));

    GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
    g_signal_connect_data(factory, "setup",
                          G_CALLBACK(+[](GtkListItemFactory*, GtkListItem* item, gpointer) {
                            GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
                            GtkWidget* twisty = gtk_button_new_with_label("");
                            gtk_widget_add_css_class(twisty, "cppsh-devtools-twisty");
                            GtkWidget* lbl = gtk_label_new("");
                            gtk_widget_set_halign(lbl, GTK_ALIGN_START);
                            gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
                            gtk_box_append(GTK_BOX(box), twisty);
                            gtk_box_append(GTK_BOX(box), lbl);
                            gtk_list_item_set_child(item, box);
                          }),
                          this, nullptr, static_cast<GConnectFlags>(0));
    g_signal_connect_data(
        factory, "bind", G_CALLBACK(+[](GtkListItemFactory*, GtkListItem* item, gpointer data) {
          auto* self = static_cast<Impl*>(data);
          auto* row = static_cast<DevRow*>(gtk_list_item_get_item(item));
          GtkWidget* box = gtk_list_item_get_child(item);
          GtkWidget* twisty = gtk_widget_get_first_child(box);
          GtkWidget* lbl = gtk_widget_get_next_sibling(twisty);
          gtk_widget_set_margin_start(box, static_cast<int>(row->depth) * 14);
          gtk_label_set_text(GTK_LABEL(lbl), row->label);
          gtk_button_set_label(GTK_BUTTON(twisty),
                               row->has_children ? (row->collapsed ? "▸" : "▾") : "");
          g_object_set_data(G_OBJECT(twisty), "node-id", GUINT_TO_POINTER(row->node_id));
          gulong old_id = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(twisty), "twisty-handler"));
          if (old_id != 0 && g_signal_handler_is_connected(twisty, old_id)) {
            g_signal_handler_disconnect(twisty, old_id);
          }
          gulong new_id = g_signal_connect_data(
              twisty, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer d) {
                auto* s = static_cast<Impl*>(d);
                NodeId nid = static_cast<NodeId>(
                    GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(b), "node-id")));
                if (s->collapsed.contains(nid))
                  s->collapsed.erase(nid);
                else
                  s->collapsed.insert(nid);
                s->rebuild_tree();
              }),
              self, nullptr, static_cast<GConnectFlags>(0));
          g_object_set_data(G_OBJECT(twisty), "twisty-handler", GSIZE_TO_POINTER(new_id));
        }),
        this, nullptr, static_cast<GConnectFlags>(0));

    GtkColumnViewColumn* col = gtk_column_view_column_new("Element", factory);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(tree_view_w), col);

    GtkWidget* tree_scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(tree_scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tree_scroll), tree_view_w);
    gtk_box_append(GTK_BOX(panel_w), tree_scroll);

    details_buf = gtk_text_buffer_new(nullptr);
    GtkWidget* details = gtk_text_view_new_with_buffer(details_buf);
    gtk_widget_add_css_class(details, "cppsh-devtools-details");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(details), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(details), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(details), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(details), 8);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(details), 8);
    GtkWidget* details_scroll = gtk_scrolled_window_new();
    gtk_widget_set_size_request(details_scroll, -1, 240);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(details_scroll), details);
    gtk_box_append(GTK_BOX(panel_w), details_scroll);

    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), pick_layer_w);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), highlight_w);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), panel_w);
  }

  ~Impl() { shutdown(); }

  void shutdown() {
    if (closed) return;
    closed = true;
    if (engine) engine->set_devtools_enabled(false);
    for (WeakWidget* ref : {&panel, &highlight, &pick_layer}) {
      if (GtkWidget* w = ref->get(); w && gtk_widget_get_parent(w) == overlay) {
        gtk_widget_unparent(w);
      }
      ref->reset(nullptr);
    }
    if (selection) g_object_unref(selection);
    if (rows) g_object_unref(rows);
    if (details_buf) g_object_unref(details_buf);
    if (css) {
      if (GdkDisplay* d = gdk_display_get_default()) {
        gtk_style_context_remove_provider_for_display(d, GTK_STYLE_PROVIDER(css));
      }
      g_object_unref(css);
    }
    snapshot.reset();
    tree_view.reset(nullptr);
    pick_button = nullptr;
    selection = nullptr;
    rows = nullptr;
    details_buf = nullptr;
  }

  void set_open(bool value) {
    if (closed || open == value) return;
    open = value;
    if (auto* pw = panel.get()) gtk_widget_set_visible(pw, open);
    if (open) {
      set_picking(true);
    } else {
      set_picking(false);
      selected_id = kInvalidNodeId;
      if (engine) engine->set_devtools_enabled(false);
    }
  }

  void set_picking(bool value) {
    picking = open && value;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(pick_button), picking);
    if (auto* plw = pick_layer.get()) {
      gtk_widget_set_visible(plw, picking);
      gtk_widget_set_can_target(plw, picking);
    }
    if (auto* hw = highlight.get()) {
      gtk_widget_set_visible(hw, picking || selected_id != kInvalidNodeId);
      gtk_widget_queue_draw(hw);
    }
    if (!picking) hover_id = kInvalidNodeId;
  }

  void draw_highlight(cairo_t* cr, int, int) {
    if (!snapshot) return;
    auto draw_box = [&](NodeId id, bool is_hover) {
      const auto* n = snapshot->find(id);
      if (!n) return;
      const auto& f = n->viewport_frame;
      if (f.width <= 0 || f.height <= 0) return;
      cairo_set_source_rgba(cr, 0.23, 0.51, 0.96, is_hover ? 0.28 : 0.18);
      cairo_rectangle(cr, f.x, f.y, f.width, f.height);
      cairo_fill(cr);
      cairo_set_source_rgba(cr, 0.23, 0.51, 0.96, 0.95);
      cairo_set_line_width(cr, 1.5);
      cairo_rectangle(cr, f.x, f.y, f.width, f.height);
      cairo_stroke(cr);

      const auto& m = n->style.margin;
      if (m.top.value_or(0) > 0 || m.left.value_or(0) > 0) {
        double mx = f.x - m.left.value_or(0);
        double my = f.y - m.top.value_or(0);
        double mw = f.width + m.left.value_or(0) + m.right.value_or(0);
        double mh = f.height + m.top.value_or(0) + m.bottom.value_or(0);
        cairo_set_source_rgba(cr, 0.98, 0.57, 0.24, 0.85);
        cairo_set_line_width(cr, 1.0);
        cairo_rectangle(cr, mx, my, mw, mh);
        cairo_stroke(cr);
      }

      std::string label = node_label(*n);
      cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 11.0);
      cairo_text_extents_t ext;
      cairo_text_extents(cr, label.c_str(), &ext);
      double lx = f.x;
      double ly = f.y - 6.0;
      if (ly - ext.height - 6.0 < 0) ly = f.y + ext.height + 10.0;
      cairo_set_source_rgba(cr, 0.05, 0.07, 0.09, 0.92);
      cairo_rectangle(cr, lx - 3, ly - ext.height - 3, ext.width + 6, ext.height + 6);
      cairo_fill(cr);
      cairo_set_source_rgb(cr, 0.88, 0.94, 1.0);
      cairo_move_to(cr, lx, ly);
      cairo_show_text(cr, label.c_str());
    };
    if (selected_id != kInvalidNodeId && selected_id != hover_id) draw_box(selected_id, false);
    if (picking && hover_id != kInvalidNodeId) draw_box(hover_id, true);
  }

  void rebuild_tree() {
    if (!snapshot) return;
    updating_selection = true;
    g_list_store_remove_all(rows);
    guint select_pos = GTK_INVALID_LIST_POSITION;
    std::function<void(NodeId, guint)> add = [&](NodeId id, guint depth) {
      const auto* n = snapshot->find(id);
      if (!n) return;
      auto* row = static_cast<DevRow*>(g_object_new(dev_row_get_type(), nullptr));
      row->node_id = static_cast<guint>(id);
      row->depth = depth;
      row->has_children = !n->children.empty();
      row->collapsed = collapsed.contains(id);
      row->label = g_strdup(node_label(*n).c_str());
      if (id == selected_id) select_pos = g_list_model_get_n_items(G_LIST_MODEL(rows));
      g_list_store_append(rows, row);
      g_object_unref(row);
      if (!row->collapsed) {
        for (NodeId cid : n->children)
          add(cid, depth + 1);
      }
    };
    add(snapshot->root_id, 0);
    if (select_pos != GTK_INVALID_LIST_POSITION && selection) {
      gtk_single_selection_set_selected(selection, select_pos);
    }
    updating_selection = false;
  }

  void update_details() {
    if (!snapshot || selected_id == kInvalidNodeId) {
      gtk_text_buffer_set_text(details_buf, "Select an element on screen or in the tree.", -1);
      return;
    }
    const auto* n = snapshot->find(selected_id);
    if (!n) return;
    std::string text = format_details(*n);
    gtk_text_buffer_set_text(details_buf, text.c_str(), static_cast<gint>(text.size()));
  }

  void update_snapshot(std::shared_ptr<const InspectionSnapshot> snap) {
    if (closed || !open) return;
    snapshot = std::move(snap);
    rebuild_tree();
    update_details();
    if (auto* hw = highlight.get()) {
      gtk_widget_set_visible(hw, picking || selected_id != kInvalidNodeId);
      gtk_widget_queue_draw(hw);
    }
  }
};

DevToolsOverlay::DevToolsOverlay(GtkWidget* parent_overlay, GtkWidget* root_view, Engine* engine)
    : impl_(std::make_unique<Impl>(parent_overlay, root_view, engine)) {}

DevToolsOverlay::~DevToolsOverlay() = default;

void DevToolsOverlay::set_open(bool open) {
  impl_->set_open(open);
}
bool DevToolsOverlay::is_open() const noexcept {
  return impl_->open;
}
void DevToolsOverlay::set_picking(bool picking) {
  impl_->set_picking(picking);
}
bool DevToolsOverlay::is_picking() const noexcept {
  return impl_->picking;
}
void DevToolsOverlay::update_snapshot(std::shared_ptr<const InspectionSnapshot> snapshot) {
  impl_->update_snapshot(std::move(snapshot));
}
void DevToolsOverlay::shutdown() {
  impl_->shutdown();
}

}  // namespace cppsh::linux_platform
