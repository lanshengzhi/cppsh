#include "cppsh/platform/linux/linux_app.hpp"
#include "cppsh/engine/bundle.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/cppsh_view.hpp"
#include "cppsh/platform/linux/devtools.hpp"
#include "cppsh/platform/linux/linux_desktop_services.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#ifdef CPPSH_HAVE_X11
#include <gdk/x11/gdkx.h>
#endif

#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <unistd.h>

namespace cppsh::linux_platform {

namespace {

std::vector<std::pair<std::string, std::span<const uint8_t>>> collect_bundle_fonts(
    const cppsh::Bundle& bundle) {
  std::vector<std::pair<std::string, std::span<const uint8_t>>> out;
  for (const auto& font_path : bundle.manifest().fonts) {
    if (auto bytes = bundle.entry_bytes(font_path)) {
      out.emplace_back(font_path, std::span<const uint8_t>{bytes->data(), bytes->size()});
    }
  }
  return out;
}

constexpr const char* kErrorOverlayCss = R"css(
.cppsh-error-banner {
  background-color: rgba(180, 24, 38, 0.94);
  color: #ffffff;
  padding: 12px 16px;
  border-radius: 10px;
  margin: 12px;
  font-family: monospace;
  font-size: 13px;
}
.cppsh-error-title {
  font-weight: bold;
  font-size: 14px;
  margin-bottom: 4px;
}
)css";

std::optional<std::string> read_text_file(const std::string& path) {
  std::ifstream ifs(path, std::ios::in | std::ios::binary);
  if (!ifs) return std::nullopt;
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

KeyEvent make_key_event(guint keyval, GdkModifierType state) {
  KeyEvent ev;
  ev.ctrl = (state & GDK_CONTROL_MASK) != 0;
  ev.shift = (state & GDK_SHIFT_MASK) != 0;
  ev.alt = (state & GDK_ALT_MASK) != 0;
  ev.meta = (state & GDK_SUPER_MASK) != 0;

  switch (keyval) {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
      ev.key = "Enter";
      return ev;
    case GDK_KEY_ISO_Left_Tab:
      ev.key = "Tab";
      ev.shift = true;
      return ev;
    case GDK_KEY_Tab:
      ev.key = "Tab";
      return ev;
    case GDK_KEY_Escape:
      ev.key = "Escape";
      return ev;
    case GDK_KEY_BackSpace:
      ev.key = "Backspace";
      return ev;
    case GDK_KEY_Delete:
    case GDK_KEY_KP_Delete:
      ev.key = "Delete";
      return ev;
    case GDK_KEY_Home:
    case GDK_KEY_KP_Home:
      ev.key = "Home";
      return ev;
    case GDK_KEY_End:
    case GDK_KEY_KP_End:
      ev.key = "End";
      return ev;
    case GDK_KEY_Page_Up:
    case GDK_KEY_KP_Page_Up:
      ev.key = "PageUp";
      return ev;
    case GDK_KEY_Page_Down:
    case GDK_KEY_KP_Page_Down:
      ev.key = "PageDown";
      return ev;
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up:
      ev.key = "ArrowUp";
      return ev;
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down:
      ev.key = "ArrowDown";
      return ev;
    case GDK_KEY_Left:
    case GDK_KEY_KP_Left:
      ev.key = "ArrowLeft";
      return ev;
    case GDK_KEY_Right:
    case GDK_KEY_KP_Right:
      ev.key = "ArrowRight";
      return ev;
    case GDK_KEY_space:
      ev.key = " ";
      return ev;
    default:
      break;
  }

  gunichar uc = gdk_keyval_to_unicode(keyval);
  if (uc >= 0x20 && uc != 0x7F) {
    char buf[8];
    int len = g_unichar_to_utf8(uc, buf);
    if (len > 0) {
      ev.key.assign(buf, static_cast<size_t>(len));
      return ev;
    }
  }

  const char* name = gdk_keyval_name(keyval);
  ev.key = name ? name : "";
  return ev;
}

CppshView* find_focused_view(GtkWindow* win) {
  if (!win) return nullptr;
  GtkWidget* cur = gtk_window_get_focus(win);
  while (cur != nullptr) {
    if (CPPSH_IS_VIEW(cur)) {
      return CPPSH_VIEW(cur);
    }
    cur = gtk_widget_get_parent(cur);
  }
  return nullptr;
}

NodeId find_focused_view_id(GtkWindow* win, NodeId fallback) {
  if (CppshView* v = find_focused_view(win)) {
    return cppsh_view_get_node_id(v);
  }
  return fallback;
}

ColorScheme detect_color_scheme() {
  if (GtkSettings* settings = gtk_settings_get_default()) {
    gboolean prefer_dark = FALSE;
    g_object_get(settings, "gtk-application-prefer-dark-theme", &prefer_dark, nullptr);
    if (prefer_dark) return ColorScheme::Dark;
  }
  return ColorScheme::Light;
}

}  // namespace

struct CppshSurface::State : public std::enable_shared_from_this<CppshSurface::State> {
  std::atomic<bool> alive{true};
  std::atomic<bool> drain_scheduled{false};
  std::mutex batch_mu;
  std::deque<MountBatch> pending_batches;

  Options options;
  GtkApplication* app = nullptr;
  GtkWindow* primary_window = nullptr;
  GtkWidget* overlay = nullptr;
  CppshView* root_view = nullptr;
  GtkWidget* error_box = nullptr;
  GtkWidget* error_label = nullptr;
  GtkCssProvider* overlay_css = nullptr;

  GtkEventController* key_ctrl = nullptr;
  GtkEventController* capture_pointer_ctrl = nullptr;
  GtkEventController* bubble_pointer_ctrl = nullptr;
  GWeakRef key_ctrl_owner_ref{};
  bool has_key_ctrl_owner_ref = false;
  GWeakRef root_view_ref{};
  bool has_root_view_ref = false;
  GWeakRef surface_ref{};
  bool has_surface_ref = false;
  gulong theme_notify_id = 0;
  gulong scale_notify_id = 0;
  gulong map_notify_id = 0;
  gulong surface_scale_notify_id = 0;
  float current_scale_factor = 1.0f;

  GFileMonitor* file_monitor = nullptr;
  guint reload_debounce_id = 0;

  std::unique_ptr<DevToolsOverlay> devtools;
  std::shared_ptr<const InspectionSnapshot> pending_snapshot;

  NodeId primary_window_node = kInvalidNodeId;
  bool syncing_focus = false;
  NodeId captured_pointer_node = kInvalidNodeId;
  int32_t captured_pointer_id = 1;
  bool pending_pointer_press = false;
  NodeId input_drag_node = kInvalidNodeId;
  bool selection_drag_active = false;
  NodeId selection_drag_node = kInvalidNodeId;
  std::unordered_set<NodeId> active_selection_nodes;
  ClickTracker primary_click_tracker;
  std::vector<NodeId> active_overlays;
  struct WeakPopoverRef {
    GWeakRef ref{};
    explicit WeakPopoverRef(GtkPopover* pop) { g_weak_ref_init(&ref, pop); }
    ~WeakPopoverRef() { g_weak_ref_clear(&ref); }
    WeakPopoverRef(const WeakPopoverRef&) = delete;
    WeakPopoverRef& operator=(const WeakPopoverRef&) = delete;
    GtkPopover* lock() {
      gpointer obj = g_weak_ref_get(&ref);
      return obj ? GTK_POPOVER(obj) : nullptr;
    }
  };
  struct MenuWeakBox {
    std::weak_ptr<State> state;
    uint64_t menu_id = 0;
  };
  static void delete_menu_weak_box(gpointer data, GClosure*) {
    delete static_cast<MenuWeakBox*>(data);
  }
  std::unordered_map<uint64_t, std::unique_ptr<WeakPopoverRef>> open_menus;
  std::unordered_map<NodeId, GtkWidget*> views;
  std::unordered_map<NodeId, GtkWindow*> secondary_windows;
  std::unordered_map<NodeId, std::string> window_ids;

  struct WindowWatch {
    GWeakRef win_ref{};
    bool has_win_ref = false;
    gulong notify_ids[4] = {0, 0, 0, 0};
    gulong realize_id = 0;
    guint debounce_id = 0;
    WindowProps applied_props{};
    bool has_applied_props = false;
    WindowBounds last_bounds{};
    bool has_last_bounds = false;
  };
  std::unordered_map<NodeId, WindowWatch> window_watches;
  std::shared_ptr<SurfaceRenderCache> render_cache = std::make_shared<SurfaceRenderCache>();
  PangoFontMap* main_font_map_ = nullptr;
  PangoContext* main_font_context_ = nullptr;
  std::vector<int> main_font_fds_;
  Animator animator;
  guint anim_tick_id = 0;
  gint64 last_frame_time_us = 0;
  std::unique_ptr<Engine> engine;

  struct WeakBox {
    std::weak_ptr<State> state;
    NodeId id = kInvalidNodeId;
  };

  static void delete_weak_box(gpointer data, GClosure*) {
    delete static_cast<WeakBox*>(data);
  }

  static void destroy_weak_box(gpointer data) {
    delete static_cast<WeakBox*>(data);
  }

  void apply_anim_updates(const std::vector<NodeAnimUpdate>& updates) {
    for (const auto& u : updates) {
      if (auto it = views.find(u.node_id); it != views.end()) {
        cppsh_view_set_anim_transform(CPPSH_VIEW(it->second), u.transform);
      }
    }
  }

  static gboolean on_anim_tick(GtkWidget*, GdkFrameClock* clock, gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    auto s = box ? box->state.lock() : nullptr;
    if (!s || !s->alive.load()) return G_SOURCE_REMOVE;
    gint64 now_us = gdk_frame_clock_get_frame_time(clock);
    double dt_s = 1.0 / 60.0;
    if (s->last_frame_time_us > 0 && now_us > s->last_frame_time_us) {
      dt_s = static_cast<double>(now_us - s->last_frame_time_us) / 1e6;
    }
    s->last_frame_time_us = now_us;

    auto updates = s->animator.step(dt_s);
    s->apply_anim_updates(updates);

    if (!s->animator.has_active_animations()) {
      s->anim_tick_id = 0;
      s->last_frame_time_us = 0;
      return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
  }

  void ensure_anim_tick() {
    if (!alive.load() || !root_view) return;
    if (animator.has_active_animations() && anim_tick_id == 0) {
      last_frame_time_us = 0;
      anim_tick_id = gtk_widget_add_tick_callback(
          GTK_WIDGET(root_view),
          &State::on_anim_tick,
          new WeakBox{weak_from_this(), kInvalidNodeId},
          &State::destroy_weak_box);
    }
  }

  void sync_capture_cursor() {
    if (!alive.load()) return;
    if (captured_pointer_node != kInvalidNodeId) {
      const char* cname = nullptr;
      GtkWidget* target_w = nullptr;
      if (auto it = views.find(captured_pointer_node); it != views.end()) {
        target_w = it->second;
        cname = cppsh_view_get_effective_cursor_name(CPPSH_VIEW(target_w));
      }
      const char* active = cname ? cname : "default";
      if (root_view) cppsh_view_set_cursor_override(root_view, active);
      for (const auto& [wid, _] : secondary_windows) {
        if (auto vit = views.find(wid); vit != views.end() && CPPSH_IS_VIEW(vit->second)) {
          cppsh_view_set_cursor_override(CPPSH_VIEW(vit->second), active);
        }
      }
      GtkWidget* ref_w = target_w ? target_w : GTK_WIDGET(root_view);
      if (ref_w) {
        if (GtkNative* native = gtk_widget_get_native(ref_w)) {
          if (GdkSurface* surf = gtk_native_get_surface(native)) {
            GdkCursor* cursor = gdk_cursor_new_from_name(active, nullptr);
            if (cursor) {
              gdk_surface_set_cursor(surf, cursor);
              g_object_unref(cursor);
            }
          }
        }
      }
    } else {
      if (root_view) cppsh_view_set_cursor_override(root_view, nullptr);
      for (const auto& [wid, _] : secondary_windows) {
        if (auto vit = views.find(wid); vit != views.end() && CPPSH_IS_VIEW(vit->second)) {
          cppsh_view_set_cursor_override(CPPSH_VIEW(vit->second), nullptr);
        }
      }
    }
  }

  void attach_surface_pointer_controllers(GtkWidget* surface_root, bool is_primary) {
    if (!surface_root) return;
    std::weak_ptr<State> weak_self = weak_from_this();

    GtkEventController* capture_pctrl = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(capture_pctrl, GTK_PHASE_CAPTURE);
    g_signal_connect_data(capture_pctrl,
                          "event",
                          G_CALLBACK(&State::on_surface_capture_pointer_event),
                          new WeakBox{weak_self, kInvalidNodeId},
                          &State::delete_weak_box,
                          static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(surface_root, capture_pctrl);

    GtkEventController* bubble_pctrl = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(bubble_pctrl, GTK_PHASE_BUBBLE);
    g_signal_connect_data(bubble_pctrl,
                          "event",
                          G_CALLBACK(&State::on_surface_bubble_pointer_event),
                          new WeakBox{weak_self, kInvalidNodeId},
                          &State::delete_weak_box,
                          static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(surface_root, bubble_pctrl);

    if (is_primary) {
      capture_pointer_ctrl = capture_pctrl;
      bubble_pointer_ctrl = bubble_pctrl;
    }
  }

  static gboolean on_surface_capture_pointer_event(GtkEventControllerLegacy* ctrl,
                                                   GdkEvent* event,
                                                   gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    auto s = box ? box->state.lock() : nullptr;
    if (!s || !s->alive.load() || !s->engine || !event) return FALSE;

    GtkWidget* surface_root = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(ctrl));
    if (!surface_root) surface_root = GTK_WIDGET(s->root_view);
    if (!surface_root) return FALSE;

    GdkEventType type = gdk_event_get_event_type(event);

    // 1. Explicit JS pointer capture takes highest priority
    if (s->captured_pointer_node != kInvalidNodeId) {
      if (type != GDK_MOTION_NOTIFY && type != GDK_BUTTON_RELEASE) {
        return FALSE;
      }

      auto it = s->views.find(s->captured_pointer_node);
      if (it == s->views.end()) {
        s->captured_pointer_node = kInvalidNodeId;
        s->sync_capture_cursor();
        return FALSE;
      }

      PointerEvent ev;
      if (!gdk_event_to_pointer_event(
              event, surface_root, it->second, s->captured_pointer_id, ev)) {
        return FALSE;
      }

      NodeId target = s->captured_pointer_node;
      if (type == GDK_MOTION_NOTIFY) {
        s->sync_capture_cursor();
        s->engine->dispatch_pointer_move(target, ev);
        return TRUE;
      }

      s->engine->dispatch_pointer_up(target, ev);
      s->captured_pointer_node = kInvalidNodeId;
      s->input_drag_node = kInvalidNodeId;
      s->pending_pointer_press = false;
      s->sync_capture_cursor();
      return TRUE;
    }

    // 2. Active <Input> drag tracking (tracks pointer cleanly even outside widget bounds)
    if (s->input_drag_node != kInvalidNodeId) {
      if (type == GDK_MOTION_NOTIFY) {
        auto it = s->views.find(s->input_drag_node);
        if (it == s->views.end()) {
          s->input_drag_node = kInvalidNodeId;
          return FALSE;
        }
        PointerEvent ev;
        if (gdk_event_to_pointer_event(event, surface_root, it->second, 1, ev)) {
          s->engine->dispatch_pointer_move(s->input_drag_node, ev);
          return TRUE;
        }
        return FALSE;
      }
      if (type == GDK_BUTTON_RELEASE && gdk_button_event_get_button(event) == GDK_BUTTON_PRIMARY) {
        NodeId drag_id = s->input_drag_node;
        s->input_drag_node = kInvalidNodeId;
        GtkWidget* target_w = nullptr;
        if (auto it = s->views.find(drag_id); it != s->views.end()) {
          target_w = it->second;
        }
        PointerEvent ev;
        if (gdk_event_to_pointer_event(event, surface_root, target_w, 1, ev)) {
          s->engine->dispatch_pointer_up(drag_id, ev);
        }
        return TRUE;
      }
    }

    // 3. Primary press: <Input> focus/drag OR scoped text selection / outside-click clear
    if (type == GDK_BUTTON_PRESS && gdk_button_event_get_button(event) == GDK_BUTTON_PRIMARY) {
      PointerEvent base_ev;
      if (!gdk_event_to_pointer_event(event, surface_root, nullptr, 1, base_ev)) {
        return FALSE;
      }

      int32_t click_count = s->primary_click_tracker.record_press(
          gdk_event_get_time(event), base_ev.client_x, base_ev.client_y);

      GtkWidget* picked =
          gtk_widget_pick(surface_root, base_ev.client_x, base_ev.client_y, GTK_PICK_DEFAULT);
      if (picked && GTK_IS_TEXT(picked)) {
        if (!s->active_selection_nodes.empty()) {
          s->engine->clear_selection();
        }
        return FALSE;
      }

      GtkWidget* hit_view = picked;
      while (hit_view && !CPPSH_IS_VIEW(hit_view)) {
        hit_view = gtk_widget_get_parent(hit_view);
      }

      if (hit_view && cppsh_view_get_kind(CPPSH_VIEW(hit_view)) == ViewKind::Input) {
        if (!s->active_selection_nodes.empty()) {
          s->engine->clear_selection();
        }
        gtk_widget_grab_focus(hit_view);
        cppsh_view_restart_caret_blink(CPPSH_VIEW(hit_view));

        PointerEvent ev;
        if (gdk_event_to_pointer_event(event, surface_root, hit_view, 1, ev)) {
          ev.click_count = click_count;
          NodeId nid = cppsh_view_get_node_id(CPPSH_VIEW(hit_view));
          s->input_drag_node = (click_count == 1) ? nid : kInvalidNodeId;
          s->engine->dispatch_pointer_down(nid, ev, click_count);
        }
        // Claim primary press on <Input> so user onPointerDown handlers never double-fire.
        return TRUE;
      }

      // Outside-press dismissal for topmost non-modal anchored popover (click still passes through).
      for (auto it = s->active_overlays.rbegin(); it != s->active_overlays.rend(); ++it) {
        auto vit = s->views.find(*it);
        if (vit == s->views.end() || !CPPSH_IS_VIEW(vit->second)) continue;
        CppshView* ov_view = CPPSH_VIEW(vit->second);
        if (cppsh_view_is_modal_overlay(ov_view)) {
          break;
        }
        bool inside = false;
        for (GtkWidget* cur = hit_view; cur != nullptr; cur = gtk_widget_get_parent(cur)) {
          if (cur == vit->second) {
            inside = true;
            break;
          }
        }
        if (!inside && cppsh_view_dismisses_on_outside_press(ov_view)) {
          s->engine->dispatch_dismiss(*it);
        }
        break;
      }

      bool in_selectable = false;
      for (GtkWidget* cur = hit_view; cur != nullptr; cur = gtk_widget_get_parent(cur)) {
        if (!CPPSH_IS_VIEW(cur)) continue;
        CppshView* cv = CPPSH_VIEW(cur);
        ViewKind k = cppsh_view_get_kind(cv);
        if (k == ViewKind::Selectable || cppsh_view_is_text_selectable(cv)) {
          in_selectable = true;
          break;
        }
        if (k == ViewKind::Overlay || k == ViewKind::Window) break;
      }

      if (in_selectable && hit_view) {
        // Blur any focused <Input> immediately so Ctrl+C copies the text selection.
        if (GtkRoot* root = gtk_widget_get_root(surface_root)) {
          GtkWidget* focused_w = gtk_root_get_focus(root);
          if (focused_w && CPPSH_IS_VIEW(focused_w) &&
              cppsh_view_get_kind(CPPSH_VIEW(focused_w)) == ViewKind::Input) {
            gtk_root_set_focus(root, nullptr);
          }
        }
        NodeId nid = cppsh_view_get_node_id(CPPSH_VIEW(hit_view));
        s->selection_drag_active = true;
        s->selection_drag_node = nid;
        if (!cppsh_view_has_pointer_down_handler(CPPSH_VIEW(hit_view))) {
          PointerEvent ev;
          if (gdk_event_to_pointer_event(event, surface_root, hit_view, 1, ev)) {
            ev.click_count = click_count;
            s->engine->dispatch_pointer_down(nid, ev);
          }
        }
        return FALSE;
      }

      if (!s->active_selection_nodes.empty()) {
        s->engine->clear_selection();
      }
      return FALSE;
    }

    if (s->selection_drag_active && type == GDK_MOTION_NOTIFY) {
      GtkWidget* target_w = nullptr;
      if (auto it = s->views.find(s->selection_drag_node); it != s->views.end()) {
        target_w = it->second;
      }
      PointerEvent ev;
      if (gdk_event_to_pointer_event(event, surface_root, target_w, 1, ev)) {
        s->engine->dispatch_pointer_move(s->selection_drag_node, ev);
        return TRUE;
      }
      return FALSE;
    }

    if (s->selection_drag_active && type == GDK_BUTTON_RELEASE &&
        gdk_button_event_get_button(event) == GDK_BUTTON_PRIMARY) {
      GtkWidget* target_w = nullptr;
      if (auto it = s->views.find(s->selection_drag_node); it != s->views.end()) {
        target_w = it->second;
      }
      PointerEvent ev;
      if (gdk_event_to_pointer_event(event, surface_root, target_w, 1, ev)) {
        s->engine->dispatch_pointer_up(s->selection_drag_node, ev);
      }
      s->selection_drag_active = false;
      s->selection_drag_node = kInvalidNodeId;
      return FALSE;
    }

    return FALSE;
  }

  static gboolean on_surface_bubble_pointer_event(GtkEventControllerLegacy* ctrl,
                                                  GdkEvent* event,
                                                  gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    auto s = box ? box->state.lock() : nullptr;
    if (!s || !s->alive.load() || !s->engine || !event) return FALSE;
    if (s->captured_pointer_node != kInvalidNodeId || !s->pending_pointer_press) return FALSE;

    GtkWidget* surface_root = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(ctrl));
    if (!surface_root) surface_root = GTK_WIDGET(s->root_view);
    if (!surface_root) return FALSE;

    GdkEventType type = gdk_event_get_event_type(event);
    if (type != GDK_MOTION_NOTIFY && type != GDK_BUTTON_RELEASE) {
      return FALSE;
    }

    PointerEvent ev;
    if (!gdk_event_to_pointer_event(
            event, surface_root, nullptr, s->captured_pointer_id, ev)) {
      return FALSE;
    }

    if (type == GDK_MOTION_NOTIFY) {
      s->engine->dispatch_pointer_move(kInvalidNodeId, ev);
    } else {
      s->pending_pointer_press = false;
      s->engine->dispatch_pointer_up(kInvalidNodeId, ev);
    }
    return FALSE;
  }

  void show_error(const std::string& msg) {
    if (!alive.load() || !error_box || !error_label) return;
    if (msg.empty()) {
      gtk_widget_set_visible(error_box, FALSE);
    } else {
      gtk_label_set_text(GTK_LABEL(error_label), msg.c_str());
      gtk_widget_set_visible(error_box, TRUE);
    }
  }

  void trigger_reload_from_disk() {
    if (!alive.load() || options.watch_path.empty() || !engine) return;
    auto src = read_text_file(options.watch_path);
    if (!src.has_value() || src->empty()) return;
    std::fprintf(
        stderr, "[cppsh] hot reload: %s (%zu bytes)\n", options.watch_path.c_str(), src->size());
    engine->reload_module(std::move(*src), options.watch_path);
  }

  static void apply_window_position(GtkWindow* win, float x, float y) {
#ifdef CPPSH_HAVE_X11
    // Best-effort positioning on X11 only; Wayland compositors own global placement.
    if (!win) return;
    GdkDisplay* dpy = gtk_widget_get_display(GTK_WIDGET(win));
    if (!dpy || !GDK_IS_X11_DISPLAY(dpy)) return;
    GtkNative* native = gtk_widget_get_native(GTK_WIDGET(win));
    if (!native) return;
    GdkSurface* surf = gtk_native_get_surface(native);
    if (!surf || !GDK_IS_X11_SURFACE(surf)) return;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    Display* xdpy = GDK_DISPLAY_XDISPLAY(dpy);
    Window xid = GDK_SURFACE_XID(surf);
    XMoveWindow(xdpy, xid, static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)));
    XFlush(xdpy);
    G_GNUC_END_IGNORE_DEPRECATIONS
#else
    (void)win;
    (void)x;
    (void)y;
#endif
  }

  void apply_window_props(NodeId id, GtkWindow* win, const WindowProps& wp) {
    if (!win) return;
    auto& w = window_watches[id];
    bool size_changed = !w.has_applied_props || w.applied_props.width != wp.width ||
                        w.applied_props.height != wp.height;
    if (size_changed && !gtk_window_is_maximized(win) && !gtk_window_is_fullscreen(win)) {
      gtk_window_set_default_size(
          win,
          std::max(120, static_cast<int>(std::lround(wp.width))),
          std::max(80, static_cast<int>(std::lround(wp.height))));
    }
    bool pos_changed =
        !w.has_applied_props || w.applied_props.x != wp.x || w.applied_props.y != wp.y;
    w.applied_props = wp;
    w.has_applied_props = true;
    if (pos_changed && wp.x.has_value() && wp.y.has_value()) {
      apply_window_position(win, *wp.x, *wp.y);
    }
    apply_gtk_window_props(win, wp);
  }

  void watch_window(NodeId id, GtkWindow* win) {
    if (!win || window_watches.contains(id)) return;
    auto& w = window_watches[id];
    g_weak_ref_init(&w.win_ref, win);
    w.has_win_ref = true;
    std::weak_ptr<State> weak_self = weak_from_this();
    static constexpr const char* kSignals[] = {
        "notify::default-width",
        "notify::default-height",
        "notify::maximized",
        "notify::fullscreen",
    };
    for (size_t i = 0; i < std::size(kSignals); ++i) {
      w.notify_ids[i] = g_signal_connect_data(
          win,
          kSignals[i],
          G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto* b = static_cast<WeakBox*>(data);
            if (auto s = b->state.lock(); s && s->alive.load()) {
              s->schedule_bounds_notify(b->id);
            }
          }),
          new WeakBox{weak_self, id},
          &State::delete_weak_box,
          static_cast<GConnectFlags>(0));
    }
    w.realize_id = g_signal_connect_data(
        win,
        "realize",
        G_CALLBACK(+[](GtkWidget* widget, gpointer data) {
          auto* b = static_cast<WeakBox*>(data);
          auto s = b->state.lock();
          if (!s || !s->alive.load()) return;
          auto it = s->window_watches.find(b->id);
          if (it == s->window_watches.end() || !it->second.has_applied_props) return;
          const auto& wp = it->second.applied_props;
          if (wp.x.has_value() && wp.y.has_value()) {
            apply_window_position(GTK_WINDOW(widget), *wp.x, *wp.y);
          }
        }),
        new WeakBox{weak_self, id},
        &State::delete_weak_box,
        static_cast<GConnectFlags>(0));
  }

  void unwatch_window(NodeId id) {
    auto it = window_watches.find(id);
    if (it == window_watches.end()) return;
    auto& w = it->second;
    if (w.debounce_id != 0) {
      g_source_remove(w.debounce_id);
      w.debounce_id = 0;
    }
    if (w.has_win_ref) {
      if (auto* obj = g_weak_ref_get(&w.win_ref)) {
        if (GTK_IS_WINDOW(obj)) {
          for (gulong hid : w.notify_ids) {
            if (hid != 0 && g_signal_handler_is_connected(obj, hid)) {
              g_signal_handler_disconnect(obj, hid);
            }
          }
          if (w.realize_id != 0 && g_signal_handler_is_connected(obj, w.realize_id)) {
            g_signal_handler_disconnect(obj, w.realize_id);
          }
        }
        g_object_unref(obj);
      }
      g_weak_ref_clear(&w.win_ref);
      w.has_win_ref = false;
    }
    window_watches.erase(it);
  }

  static gboolean on_bounds_debounce(gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    auto s = box ? box->state.lock() : nullptr;
    if (!s || !s->alive.load()) return G_SOURCE_REMOVE;
    auto it = s->window_watches.find(box->id);
    if (it == s->window_watches.end()) return G_SOURCE_REMOVE;
    it->second.debounce_id = 0;
    if (!it->second.applied_props.has_on_bounds_change || !s->engine) {
      return G_SOURCE_REMOVE;
    }
    if (!it->second.has_win_ref) return G_SOURCE_REMOVE;
    auto* obj = g_weak_ref_get(&it->second.win_ref);
    if (!obj) return G_SOURCE_REMOVE;
    auto* win = GTK_WINDOW(obj);
    gint width = 0, height = 0;
    gtk_window_get_default_size(win, &width, &height);
    WindowBounds b{static_cast<Points>(width),
                   static_cast<Points>(height),
                   gtk_window_is_maximized(win) != FALSE,
                   gtk_window_is_fullscreen(win) != FALSE};
    g_object_unref(obj);
    if (!it->second.has_last_bounds || !(it->second.last_bounds == b)) {
      it->second.last_bounds = b;
      it->second.has_last_bounds = true;
      s->engine->dispatch_window_bounds_change(box->id, b);
    }
    return G_SOURCE_REMOVE;
  }

  void schedule_bounds_notify(NodeId id) {
    if (!alive.load()) return;
    auto it = window_watches.find(id);
    if (it == window_watches.end() || !it->second.applied_props.has_on_bounds_change) {
      return;
    }
    if (it->second.debounce_id != 0) {
      g_source_remove(it->second.debounce_id);
    }
    it->second.debounce_id = g_timeout_add_full(
        G_PRIORITY_DEFAULT,
        150,
        &State::on_bounds_debounce,
        new WeakBox{weak_from_this(), id},
        &State::destroy_weak_box);
  }

  static std::string format_gtk_accel(std::string_view shortcut) {
    if (shortcut.empty()) return {};
    if (shortcut.find('<') != std::string_view::npos) return std::string(shortcut);
    std::string out;
    size_t start = 0;
    while (start < shortcut.size()) {
      size_t plus = shortcut.find('+', start);
      std::string_view tok =
          (plus == std::string_view::npos) ? shortcut.substr(start) : shortcut.substr(start, plus - start);
      if (tok == "Ctrl" || tok == "Control" || tok == "CmdOrCtrl") out += "<Control>";
      else if (tok == "Shift") out += "<Shift>";
      else if (tok == "Alt") out += "<Alt>";
      else if (tok == "Meta" || tok == "Super" || tok == "Cmd") out += "<Super>";
      else if (tok == "Enter") out += "Return";
      else if (tok == "Esc") out += "Escape";
      else out.append(tok);
      if (plus == std::string_view::npos) break;
      start = plus + 1;
    }
    return out;
  }

  static void populate_gmenu(GMenu* menu,
                             const std::vector<MenuItem>& items,
                             GSimpleActionGroup* ag,
                             const std::string& prefix,
                             const std::weak_ptr<State>& weak_self,
                             uint64_t menu_id,
                             uint32_t& next_action_idx) {
    for (const auto& item : items) {
      if (item.kind == MenuItemKind::Separator) {
        GMenu* section = g_menu_new();
        g_menu_append_section(menu, nullptr, G_MENU_MODEL(section));
        g_object_unref(section);
        continue;
      }
      if (item.kind == MenuItemKind::Submenu) {
        GMenu* sub = g_menu_new();
        populate_gmenu(sub, item.submenu, ag, prefix, weak_self, menu_id, next_action_idx);
        g_menu_append_submenu(menu, item.label.c_str(), G_MENU_MODEL(sub));
        g_object_unref(sub);
        continue;
      }

      std::string action_name = "item-" + std::to_string(next_action_idx++);
      GSimpleAction* action = nullptr;
      if (item.checked) {
        action = g_simple_action_new_stateful(
            action_name.c_str(), nullptr, g_variant_new_boolean(TRUE));
      } else {
        action = g_simple_action_new(action_name.c_str(), nullptr);
      }
      g_simple_action_set_enabled(action, item.enabled ? TRUE : FALSE);

      // Store the stable item id on the action for the activation handler.
      g_object_set_data_full(G_OBJECT(action),
                             "cppsh-item-id",
                             g_strdup(item.id.c_str()),
                             [](gpointer p) { g_free(p); });

      if (item.checked) {
        g_signal_connect_data(
            action,
            "change-state",
            G_CALLBACK(+[](GSimpleAction* act, GVariant* val, gpointer data) {
              g_simple_action_set_state(act, val);
              auto* box = static_cast<MenuWeakBox*>(data);
              auto s = box ? box->state.lock() : nullptr;
              if (s && s->alive.load() && s->engine) {
                const char* raw_id = static_cast<const char*>(g_object_get_data(G_OBJECT(act), "cppsh-item-id"));
                s->engine->dispatch_menu_select(box->menu_id, raw_id ? raw_id : "");
              }
            }),
            new MenuWeakBox{weak_self, menu_id},
            &State::delete_menu_weak_box,
            static_cast<GConnectFlags>(0));
      } else {
        g_signal_connect_data(
            action,
            "activate",
            G_CALLBACK(+[](GSimpleAction* act, GVariant*, gpointer data) {
              auto* box = static_cast<MenuWeakBox*>(data);
              auto s = box ? box->state.lock() : nullptr;
              if (s && s->alive.load() && s->engine) {
                const char* raw_id = static_cast<const char*>(g_object_get_data(G_OBJECT(act), "cppsh-item-id"));
                s->engine->dispatch_menu_select(box->menu_id, raw_id ? raw_id : "");
              }
            }),
            new MenuWeakBox{weak_self, menu_id},
            &State::delete_menu_weak_box,
            static_cast<GConnectFlags>(0));
      }

      g_action_map_add_action(G_ACTION_MAP(ag), G_ACTION(action));
      GMenuItem* mi = g_menu_item_new(item.label.c_str(), nullptr);
      std::string full_action = prefix + "." + action_name;
      g_menu_item_set_action_and_target(mi, full_action.c_str(), nullptr);
      if (std::string accel = format_gtk_accel(item.shortcut); !accel.empty()) {
        g_menu_item_set_attribute(mi, "accel", "s", accel.c_str());
      }
      g_menu_append_item(menu, mi);
      g_object_unref(mi);
      g_object_unref(action);
    }
  }

  void show_popup_menu(const MountShowMenu& sm) {
    close_popup_menu(sm.menu_id);
    const auto& opts = *sm.options;

    GtkWidget* parent_w = GTK_WIDGET(root_view);
    GdkRectangle point{0, 0, 1, 1};
    if (opts.anchor != kInvalidNodeId) {
      if (auto it = views.find(opts.anchor); it != views.end()) {
        parent_w = it->second;
        point.width = std::max(1, gtk_widget_get_width(parent_w));
        point.height = std::max(1, gtk_widget_get_height(parent_w));
      }
    } else if (opts.anchor_rect.has_value()) {
      point.x = static_cast<int>(std::lround(opts.anchor_rect->x));
      point.y = static_cast<int>(std::lround(opts.anchor_rect->y));
      point.width = std::max(1, static_cast<int>(std::lround(opts.anchor_rect->width)));
      point.height = std::max(1, static_cast<int>(std::lround(opts.anchor_rect->height)));
    }

    GMenu* model = g_menu_new();
    GSimpleActionGroup* ag = g_simple_action_group_new();
    std::string prefix = "cppsh-menu-" + std::to_string(sm.menu_id);
    uint32_t next_action_idx = 0;
    populate_gmenu(model, opts.items, ag, prefix, weak_from_this(), sm.menu_id, next_action_idx);

    GtkPopoverMenu* pop = GTK_POPOVER_MENU(
        gtk_popover_menu_new_from_model_full(G_MENU_MODEL(model), GTK_POPOVER_MENU_NESTED));
    gtk_popover_set_autohide(GTK_POPOVER(pop), TRUE);
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &point);
    GtkPositionType pos = GTK_POS_BOTTOM;
    switch (opts.placement) {
      case PopoverPlacement::TopStart:
      case PopoverPlacement::Top:
      case PopoverPlacement::TopEnd:
        pos = GTK_POS_TOP;
        break;
      case PopoverPlacement::LeftStart:
      case PopoverPlacement::Left:
      case PopoverPlacement::LeftEnd:
        pos = GTK_POS_LEFT;
        break;
      case PopoverPlacement::RightStart:
      case PopoverPlacement::Right:
      case PopoverPlacement::RightEnd:
        pos = GTK_POS_RIGHT;
        break;
      default:
        pos = GTK_POS_BOTTOM;
        break;
    }
    gtk_popover_set_position(GTK_POPOVER(pop), pos);
    gtk_widget_insert_action_group(GTK_WIDGET(pop), prefix.c_str(), G_ACTION_GROUP(ag));
    g_object_unref(ag);
    g_object_unref(model);

    g_signal_connect_data(
        pop,
        "closed",
        G_CALLBACK(+[](GtkPopover* /*popover*/, gpointer data) {
          auto* box = static_cast<MenuWeakBox*>(data);
          auto s = box ? box->state.lock() : nullptr;
          if (!s || !s->alive.load()) return;
          uint64_t mid = box->menu_id;
          auto it = s->open_menus.find(mid);
          if (it == s->open_menus.end()) return;
          GtkPopover* p = it->second->lock();
          s->open_menus.erase(it);
          if (p) {
            if (gtk_widget_get_parent(GTK_WIDGET(p)) != nullptr) {
              gtk_widget_unparent(GTK_WIDGET(p));
            }
            g_object_unref(p);
          }
          if (s->engine) s->engine->dispatch_menu_close(mid);
        }),
        new MenuWeakBox{weak_from_this(), sm.menu_id},
        &State::delete_menu_weak_box,
        static_cast<GConnectFlags>(0));

    gtk_widget_set_parent(GTK_WIDGET(pop), parent_w);
    open_menus[sm.menu_id] = std::make_unique<WeakPopoverRef>(GTK_POPOVER(pop));
    gtk_popover_popup(GTK_POPOVER(pop));
  }

  void close_popup_menu(uint64_t menu_id) {
    auto it = open_menus.find(menu_id);
    if (it == open_menus.end()) return;
    GtkPopover* pop = it->second->lock();
    open_menus.erase(it);
    if (pop) {
      gtk_popover_popdown(pop);
      if (gtk_widget_get_parent(GTK_WIDGET(pop)) != nullptr) {
        gtk_widget_unparent(GTK_WIDGET(pop));
      }
      g_object_unref(pop);
    }
    if (engine) engine->dispatch_menu_close(menu_id);
  }

  void close_all_popup_menus() {
    while (!open_menus.empty()) {
      close_popup_menu(open_menus.begin()->first);
    }
  }

  void remove_from_overlay_if_present(NodeId id, GtkWidget* w) {
    auto it = std::find(active_overlays.begin(), active_overlays.end(), id);
    if (it != active_overlays.end()) {
      active_overlays.erase(it);
      if (overlay && gtk_widget_get_parent(w) == overlay) {
        gtk_overlay_remove_overlay(GTK_OVERLAY(overlay), w);
      }
    }
  }

  void ensure_secondary_window(NodeId id, const WindowProps& wp) {
    auto it = views.find(id);
    if (it == views.end()) return;
    GtkWidget* view_w = it->second;

    auto wit = secondary_windows.find(id);
    if (wit == secondary_windows.end()) {
      GtkWidget* win = app ? gtk_application_window_new(app) : gtk_window_new();
      gtk_window_set_title(GTK_WINDOW(win), wp.title.c_str());
      gtk_window_set_default_size(GTK_WINDOW(win),
                                  std::max(120, static_cast<int>(std::lround(wp.width))),
                                  std::max(80, static_cast<int>(std::lround(wp.height))));

      if (gtk_widget_get_parent(view_w) != nullptr) {
        gtk_widget_unparent(view_w);
      }
      gtk_window_set_child(GTK_WINDOW(win), view_w);

      std::weak_ptr<State> weak_self = weak_from_this();
      cppsh_view_set_resize_callback(CPPSH_VIEW(view_w), [weak_self, id](Size sz) {
        if (auto s = weak_self.lock(); s && s->alive.load() && s->engine) {
          s->engine->resize_window(id, sz);
        }
      });

      g_signal_connect_data(
          win,
          "close-request",
          G_CALLBACK(+[](GtkWindow* /*w*/, gpointer data) -> gboolean {
            auto* b = static_cast<WeakBox*>(data);
            if (auto s = b->state.lock(); s && s->alive.load() && s->engine) {
              s->engine->dispatch_close(b->id);
            }
            return FALSE;
          }),
          new WeakBox{weak_self, id},
          &State::delete_weak_box,
          static_cast<GConnectFlags>(0));

      GtkEventController* kctrl = gtk_event_controller_key_new();
      gtk_event_controller_set_propagation_phase(kctrl, GTK_PHASE_CAPTURE);
      g_signal_connect_data(
          kctrl,
          "key-pressed",
          G_CALLBACK(+[](GtkEventControllerKey* ctrl,
                         guint keyval,
                         guint,
                         GdkModifierType st,
                         gpointer data) -> gboolean {
            auto* b = static_cast<WeakBox*>(data);
            if (auto s = b->state.lock(); s && s->alive.load() && s->engine) {
              GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(ctrl));
              GtkWindow* win = GTK_IS_WINDOW(w) ? GTK_WINDOW(w) : nullptr;
              CppshView* focused_view = find_focused_view(win);
              if (focused_view && cppsh_view_get_kind(focused_view) == ViewKind::Native) {
                return FALSE;
              }
              NodeId target = focused_view ? cppsh_view_get_node_id(focused_view) : b->id;
              if (focused_view && cppsh_view_get_kind(focused_view) == ViewKind::Input) {
                GdkEvent* gdk_ev =
                    gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
                std::string committed;
                if (!cppsh_view_filter_input_key(focused_view, gdk_ev, keyval, st, committed)) {
                  return TRUE;
                }
                KeyEvent kev = make_key_event(keyval, st);
                if (!committed.empty()) kev.key = std::move(committed);
                s->engine->dispatch_key_down(target, std::move(kev));
                return TRUE;
              }
              s->engine->dispatch_key_down(target, make_key_event(keyval, st));
              if (keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab) {
                return TRUE;
              }
            }
            return FALSE;
          }),
          new WeakBox{weak_self, id},
          &State::delete_weak_box,
          static_cast<GConnectFlags>(0));
      g_signal_connect_data(
          kctrl,
          "key-released",
          G_CALLBACK(+[](GtkEventControllerKey* ctrl,
                         guint keyval,
                         guint,
                         GdkModifierType st,
                         gpointer data) {
            auto* b = static_cast<WeakBox*>(data);
            if (auto s = b->state.lock(); s && s->alive.load() && s->engine) {
              GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(ctrl));
              NodeId target = find_focused_view_id(GTK_IS_WINDOW(w) ? GTK_WINDOW(w) : nullptr, b->id);
              s->engine->dispatch_key_up(target, make_key_event(keyval, st));
            }
          }),
          new WeakBox{weak_self, id},
          &State::delete_weak_box,
          static_cast<GConnectFlags>(0));
      gtk_widget_add_controller(win, kctrl);
      attach_surface_pointer_controllers(view_w, /*is_primary=*/false);

      secondary_windows[id] = GTK_WINDOW(win);
      window_ids[id] = wp.id;
      watch_window(id, GTK_WINDOW(win));
      apply_window_props(id, GTK_WINDOW(win), wp);
      gtk_window_present(GTK_WINDOW(win));
    } else {
      window_ids[id] = wp.id;
      apply_window_props(id, wit->second, wp);
    }
  }

  void propagate_scale_factor(float scale) {
    if (!std::isfinite(scale) || scale <= 0.0f) return;
    if (std::fabs(current_scale_factor - scale) <= 0.001f) return;
    current_scale_factor = scale;
    for (const auto& [id, w] : views) {
      if (!CPPSH_IS_VIEW(w)) continue;
      ViewKind k = cppsh_view_get_kind(CPPSH_VIEW(w));
      if (k == ViewKind::Image || k == ViewKind::Icon) {
        cppsh_view_set_scale_factor(CPPSH_VIEW(w), scale);
      }
    }
    if (engine) {
      engine->set_scale_factor(scale);
    }
  }

  GtkWindow* resolve_window_for_action(const WindowActionRequest& req) const noexcept {
    if (req.node_id != kInvalidNodeId) {
      if (req.node_id == primary_window_node) return primary_window;
      if (auto it = secondary_windows.find(req.node_id); it != secondary_windows.end()) {
        return it->second;
      }
    }
    if (!req.window_id.empty()) {
      for (const auto& [nid, wid] : window_ids) {
        if (wid == req.window_id) {
          if (nid == primary_window_node) return primary_window;
          if (auto it = secondary_windows.find(nid); it != secondary_windows.end()) {
            return it->second;
          }
        }
      }
      return nullptr;
    }
    return primary_window;
  }
  void apply_batch(const MountBatch& batch) {
    std::weak_ptr<State> weak_self = weak_from_this();
    for (const auto& item : batch.items) {
      if (const auto* create = std::get_if<MountCreateView>(&item)) {
        CppshView* v = cppsh_view_new(create->id, create->kind, render_cache);
        if (create->kind == ViewKind::Image || create->kind == ViewKind::Icon) {
          cppsh_view_set_scale_factor(v, current_scale_factor);
        }
        cppsh_view_set_focus_callbacks(
            v,
            [weak_self](NodeId nid) {
              if (auto s = weak_self.lock();
                  s && s->alive.load() && !s->syncing_focus && s->engine) {
                s->engine->dispatch_focus(nid);
              }
            },
            [weak_self](NodeId nid) {
              if (auto s = weak_self.lock();
                  s && s->alive.load() && !s->syncing_focus && s->engine) {
                s->engine->dispatch_blur(nid);
              }
            });
        if (create->kind == ViewKind::Input) {
          InputEventCallbacks icbs;
          icbs.on_scroll = [weak_self](NodeId nid, Points dx, Points dy) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_input_scroll(nid, dx, dy);
          };
          icbs.on_ime_preedit = [weak_self](NodeId nid, std::string pre, uint32_t cur) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_ime_preedit(nid, std::move(pre), cur);
          };
          icbs.on_ime_commit = [weak_self](NodeId nid, std::string txt) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_ime_commit(nid, std::move(txt));
          };
          cppsh_view_set_input_callbacks(v, std::move(icbs));
        }
        GtkWidget* w = GTK_WIDGET(v);
        g_object_ref_sink(w);
        views[create->id] = w;
      } else if (const auto* ins = std::get_if<MountInsertView>(&item)) {
        auto pit = views.find(ins->parent);
        auto cit = views.find(ins->child);
        if (pit == views.end() || cit == views.end()) continue;
        GtkWidget* parent = pit->second;
        GtkWidget* child = cit->second;
        ViewKind child_kind = cppsh_view_get_kind(CPPSH_VIEW(child));

        if (child_kind == ViewKind::Overlay) {
          if (overlay && gtk_widget_get_parent(child) != overlay) {
            if (gtk_widget_get_parent(child) != nullptr) {
              gtk_widget_unparent(child);
            }
            gtk_overlay_add_overlay(GTK_OVERLAY(overlay), child);
            active_overlays.push_back(ins->child);
          }
          continue;
        }

        if (child_kind == ViewKind::Window && secondary_windows.contains(ins->child)) {
          continue;
        }

        if (gtk_widget_get_parent(child) != nullptr) {
          gtk_widget_unparent(child);
        }

        if (ins->index == 0) {
          gtk_widget_insert_after(child, parent, nullptr);
        } else {
          GtkWidget* prev = gtk_widget_get_first_child(parent);
          uint32_t idx = 0;
          while (prev != nullptr && idx + 1 < ins->index) {
            GtkWidget* next = gtk_widget_get_next_sibling(prev);
            if (!next) break;
            prev = next;
            ++idx;
          }
          gtk_widget_insert_after(child, parent, prev);
        }
        gtk_widget_queue_allocate(parent);
      } else if (const auto* rem = std::get_if<MountRemoveView>(&item)) {
        auto cit = views.find(rem->child);
        if (cit == views.end()) continue;
        GtkWidget* child = cit->second;
        remove_from_overlay_if_present(rem->child, child);
        if (GtkWidget* p = gtk_widget_get_parent(child); p && !GTK_IS_WINDOW(p)) {
          gtk_widget_unparent(child);
          gtk_widget_queue_allocate(p);
        }
      } else if (const auto* dst = std::get_if<MountDestroyView>(&item)) {
        unwatch_window(dst->id);
        if (auto wit = secondary_windows.find(dst->id); wit != secondary_windows.end()) {
          GtkWindow* sw = wit->second;
          secondary_windows.erase(wit);
          gtk_window_set_child(sw, nullptr);
          gtk_window_destroy(sw);
        }
        if (primary_window_node == dst->id) {
          primary_window_node = kInvalidNodeId;
        }
        window_ids.erase(dst->id);
        if (captured_pointer_node == dst->id) {
          captured_pointer_node = kInvalidNodeId;
          sync_capture_cursor();
        }
        if (input_drag_node == dst->id) {
          input_drag_node = kInvalidNodeId;
        }
        active_selection_nodes.erase(dst->id);
        if (selection_drag_node == dst->id) {
          selection_drag_active = false;
          selection_drag_node = kInvalidNodeId;
        }
        auto cit = views.find(dst->id);
        if (cit == views.end()) continue;
        GtkWidget* w = cit->second;
        views.erase(cit);
        remove_from_overlay_if_present(dst->id, w);
        if (gtk_widget_get_parent(w) != nullptr) {
          gtk_widget_unparent(w);
        }
        g_object_unref(w);
      } else if (const auto* frame = std::get_if<MountSetFrame>(&item)) {
        if (auto it = views.find(frame->id); it != views.end()) {
          cppsh_view_set_frame(CPPSH_VIEW(it->second), frame->frame);
        }
      } else if (const auto* style = std::get_if<MountSetViewStyle>(&item)) {
        if (auto it = views.find(style->id); it != views.end()) {
          cppsh_view_set_style(CPPSH_VIEW(it->second), style->style);
          if (style->id == captured_pointer_node) {
            sync_capture_cursor();
          }
        }
      } else if (const auto* text = std::get_if<MountSetTextLayout>(&item)) {
        if (auto it = views.find(text->id); it != views.end()) {
          cppsh_view_set_text_layout(CPPSH_VIEW(it->second), text->layout);
        }
      } else if (const auto* ts = std::get_if<MountSetTextSelectable>(&item)) {
        if (auto it = views.find(ts->id); it != views.end()) {
          cppsh_view_set_text_selectable(CPPSH_VIEW(it->second), ts->selectable);
        }
      } else if (const auto* tsel = std::get_if<MountSetTextSelection>(&item)) {
        if (tsel->rects.empty()) {
          active_selection_nodes.erase(tsel->id);
        } else {
          active_selection_nodes.insert(tsel->id);
        }
        if (auto it = views.find(tsel->id); it != views.end()) {
          cppsh_view_set_text_selection(CPPSH_VIEW(it->second), tsel->rects, tsel->color);
        }
      } else if (const auto* sc = std::get_if<MountSetScrollConfig>(&item)) {
        if (auto it = views.find(sc->id); it != views.end()) {
          cppsh_view_set_scroll_config(CPPSH_VIEW(it->second), sc->config);
        }
      } else if (const auto* scs = std::get_if<MountSetScrollContentSize>(&item)) {
        if (auto it = views.find(scs->id); it != views.end()) {
          cppsh_view_set_scroll_content_size(CPPSH_VIEW(it->second), scs->content_size);
        }
      } else if (const auto* ip = std::get_if<MountSetInputProps>(&item)) {
        if (auto it = views.find(ip->id); it != views.end()) {
          cppsh_view_set_input_props(CPPSH_VIEW(it->second), ip->props);
        }
      } else if (const auto* ist = std::get_if<MountSetInputState>(&item)) {
        if (auto it = views.find(ist->id); it != views.end()) {
          cppsh_view_set_input_state(CPPSH_VIEW(it->second), ist->state);
        }
      } else if (const auto* img = std::get_if<MountSetImageProps>(&item)) {
        if (auto it = views.find(img->id); it != views.end()) {
          cppsh_view_set_image_props(CPPSH_VIEW(it->second), img->props);
        }
      } else if (const auto* ic = std::get_if<MountSetIconProps>(&item)) {
        if (auto it = views.find(ic->id); it != views.end()) {
          cppsh_view_set_icon_props(CPPSH_VIEW(it->second), ic->props);
        }
      } else if (const auto* ov = std::get_if<MountSetOverlayProps>(&item)) {
        if (auto it = views.find(ov->id); it != views.end()) {
          cppsh_view_set_overlay_props(CPPSH_VIEW(it->second), ov->props);
        }
      } else if (const auto* wp = std::get_if<MountSetWindowProps>(&item)) {
        window_ids[wp->id] = wp->props.id;
        if (wp->props.is_primary) {
          primary_window_node = wp->id;
          if (primary_window) {
            watch_window(wp->id, primary_window);
            apply_window_props(wp->id, primary_window, wp->props);
          }
          if (!wp->props.title.empty() && options.on_title_change) {
            options.on_title_change(wp->props.title);
          }
        } else {
          ensure_secondary_window(wp->id, wp->props);
        }
      } else if (const auto* np = std::get_if<MountSetNativeProps>(&item)) {
        if (auto it = views.find(np->id); it != views.end()) {
          auto* view = CPPSH_VIEW(it->second);
          if (!cppsh_view_has_native_widget(view)) {
            auto fit = options.native_widgets.find(np->props.component);
            if (fit != options.native_widgets.end() && fit->second) {
              NodeId nid = np->id;
              auto host = fit->second(nid, [weak_self, nid](NativeValue payload) {
                if (auto s = weak_self.lock(); s && s->alive.load() && s->engine) {
                  s->engine->dispatch_native_event(nid, std::move(payload));
                }
              });
              cppsh_view_attach_native_widget(view, host.widget, std::move(host.on_props));
            }
          }
          cppsh_view_update_native_props(view, np->props.props);
        }
      } else if (const auto* mask = std::get_if<MountSetEventMask>(&item)) {
        if (auto it = views.find(mask->id); it != views.end()) {
          ViewEventCallbacks cbs;
          cbs.on_press = [weak_self](NodeId nid) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_press(nid);
          };
          cbs.on_span_press = [weak_self](NodeId nid, Points x, Points y) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_span_press(nid, x, y);
          };
          cbs.on_span_hover = [weak_self](NodeId nid, Points x, Points y, bool inside) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_span_hover(nid, x, y, inside);
          };
          cbs.on_change_text = [weak_self](NodeId nid, std::string txt) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_change_text(nid, std::move(txt));
          };
          cbs.on_submit = [weak_self](NodeId nid, std::string txt) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_submit(nid, std::move(txt));
          };
          cbs.on_scroll = [weak_self](NodeId nid, ScrollMetrics metrics) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_scroll(nid, metrics);
          };
          cbs.on_dismiss = [weak_self](NodeId nid) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_dismiss(nid);
          };
          cbs.on_hover_in = [weak_self](NodeId nid) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_hover_in(nid);
          };
          cbs.on_hover_out = [weak_self](NodeId nid) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_hover_out(nid);
          };
          cbs.on_native_hover = [weak_self](NodeId nid, bool hovered) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_native_hover(nid, hovered);
          };
          cbs.on_native_active = [weak_self](NodeId nid, bool pressed) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_native_active(nid, pressed);
          };
          cbs.on_focus = [weak_self](NodeId nid) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_focus(nid);
          };
          cbs.on_blur = [weak_self](NodeId nid) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_blur(nid);
          };
          cbs.on_pointer_down = [weak_self](NodeId nid, PointerEvent ev) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine) {
              s->pending_pointer_press = true;
              s->engine->dispatch_pointer_down(nid, ev);
            }
          };
          cbs.on_pointer_move = [weak_self](NodeId nid, PointerEvent ev) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_pointer_move(nid, ev);
          };
          cbs.on_pointer_up = [weak_self](NodeId nid, PointerEvent ev) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine) {
              s->pending_pointer_press = false;
              s->engine->dispatch_pointer_up(nid, ev);
            }
          };
          cbs.on_context_menu = [weak_self](NodeId nid, ContextMenuEvent ev) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_context_menu(nid, ev);
          };
          cbs.on_file_drop = [weak_self](NodeId nid, FileDropEvent ev) {
            if (auto s = weak_self.lock(); s && s->alive.load() && s->engine)
              s->engine->dispatch_file_drop(nid, std::move(ev));
          };
          cppsh_view_set_event_mask(CPPSH_VIEW(it->second), mask->mask, std::move(cbs));
        }
      } else if (const auto* sm = std::get_if<MountShowMenu>(&item)) {
        show_popup_menu(*sm);
      } else if (const auto* cm = std::get_if<MountCloseMenu>(&item)) {
        if (cm->menu_id == 0) close_all_popup_menus();
        else close_popup_menu(cm->menu_id);
      } else if (const auto* tt = std::get_if<MountSetTooltip>(&item)) {
        if (auto it = views.find(tt->id); it != views.end()) {
          cppsh_view_set_tooltip(CPPSH_VIEW(it->second), tt->tooltip);
        }
      } else if (const auto* la = std::get_if<MountSetLayoutAnimation>(&item)) {
        if (auto it = views.find(la->id); it != views.end()) {
          cppsh_view_set_layout_animation(CPPSH_VIEW(it->second), la->config);
        }
      } else if (const auto* title = std::get_if<MountSetWindowTitle>(&item)) {
        if (primary_window) {
          gtk_window_set_title(primary_window, title->title.c_str());
        }
        if (options.on_title_change) {
          options.on_title_change(title->title);
        }
      } else if (const auto* aop = std::get_if<MountAnimOp>(&item)) {
        animator.apply(aop->anim);
      } else if (const auto* foc = std::get_if<MountSetFocus>(&item)) {
        syncing_focus = true;
        if (foc->id == kInvalidNodeId) {
          if (root_view) {
            if (GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(root_view))) {
              gtk_root_set_focus(root, nullptr);
            }
          }
          for (const auto& [_, sw] : secondary_windows) {
            gtk_root_set_focus(GTK_ROOT(sw), nullptr);
          }
        } else if (auto it = views.find(foc->id); it != views.end()) {
          cppsh_view_grab_focus(CPPSH_VIEW(it->second));
        }
        syncing_focus = false;
      } else if (const auto* cap = std::get_if<MountSetPointerCapture>(&item)) {
        if (cap->captured) {
          if (views.contains(cap->id)) {
            captured_pointer_node = cap->id;
            captured_pointer_id = cap->pointer_id;
            pending_pointer_press = false;
            sync_capture_cursor();
          }
        } else if (captured_pointer_node == cap->id && captured_pointer_id == cap->pointer_id) {
          captured_pointer_node = kInvalidNodeId;
          sync_capture_cursor();
        }
      } else if (const auto* sc_off = std::get_if<MountSetScrollOffset>(&item)) {
        if (auto it = views.find(sc_off->id); it != views.end()) {
          cppsh_view_set_scroll_offset(CPPSH_VIEW(it->second), sc_off->offset, sc_off->animated);
        }
      }
    }

    auto immediate = animator.flush_dirty();
    apply_anim_updates(immediate);
    ensure_anim_tick();
  }

  void drain_batches() {
    drain_scheduled.store(false, std::memory_order_release);
    if (!alive.load()) return;
    std::deque<MountBatch> local;
    {
      std::lock_guard lock(batch_mu);
      local.swap(pending_batches);
    }
    for (const auto& b : local) {
      apply_batch(b);
    }
    if (devtools) {
      std::shared_ptr<const InspectionSnapshot> snap;
      {
        std::lock_guard lock(batch_mu);
        snap = std::move(pending_snapshot);
      }
      if (snap) devtools->update_snapshot(std::move(snap));
    }
  }

  void shutdown() {
    if (!alive.exchange(false)) return;

    if (has_key_ctrl_owner_ref) {
      if (auto* owner = static_cast<GtkWidget*>(g_weak_ref_get(&key_ctrl_owner_ref))) {
        if (key_ctrl) {
          gtk_widget_remove_controller(owner, key_ctrl);
        }
        g_object_unref(owner);
      }
      g_weak_ref_clear(&key_ctrl_owner_ref);
      has_key_ctrl_owner_ref = false;
      key_ctrl = nullptr;
    }
    if (theme_notify_id != 0) {
      if (GtkSettings* settings = gtk_settings_get_default()) {
        if (g_signal_handler_is_connected(settings, theme_notify_id)) {
          g_signal_handler_disconnect(settings, theme_notify_id);
        }
      }
      theme_notify_id = 0;
    }
    if (has_root_view_ref) {
      if (auto* rv = static_cast<GtkWidget*>(g_weak_ref_get(&root_view_ref))) {
        if (capture_pointer_ctrl) {
          gtk_widget_remove_controller(rv, capture_pointer_ctrl);
        }
        if (bubble_pointer_ctrl) {
          gtk_widget_remove_controller(rv, bubble_pointer_ctrl);
        }
        if (scale_notify_id != 0 && g_signal_handler_is_connected(rv, scale_notify_id)) {
          g_signal_handler_disconnect(rv, scale_notify_id);
        }
        if (map_notify_id != 0 && g_signal_handler_is_connected(rv, map_notify_id)) {
          g_signal_handler_disconnect(rv, map_notify_id);
        }
        if (anim_tick_id != 0) {
          gtk_widget_remove_tick_callback(rv, anim_tick_id);
        }
        g_object_unref(rv);
      }
      g_weak_ref_clear(&root_view_ref);
      has_root_view_ref = false;
      capture_pointer_ctrl = nullptr;
      bubble_pointer_ctrl = nullptr;
      scale_notify_id = 0;
      map_notify_id = 0;
      anim_tick_id = 0;
    }
    if (has_surface_ref) {
      if (auto* surf = g_weak_ref_get(&surface_ref)) {
        if (surface_scale_notify_id != 0 &&
            g_signal_handler_is_connected(surf, surface_scale_notify_id)) {
          g_signal_handler_disconnect(surf, surface_scale_notify_id);
        }
        g_object_unref(surf);
      }
      g_weak_ref_clear(&surface_ref);
      has_surface_ref = false;
      surface_scale_notify_id = 0;
    }
    captured_pointer_node = kInvalidNodeId;
    pending_pointer_press = false;
    input_drag_node = kInvalidNodeId;
    selection_drag_active = false;
    selection_drag_node = kInvalidNodeId;
    active_selection_nodes.clear();

    animator.clear();
    while (!window_watches.empty()) {
      unwatch_window(window_watches.begin()->first);
    }
    if (reload_debounce_id != 0) {
      g_source_remove(reload_debounce_id);
      reload_debounce_id = 0;
    }
    if (file_monitor) {
      g_file_monitor_cancel(file_monitor);
      g_object_unref(file_monitor);
      file_monitor = nullptr;
    }
    if (devtools) {
      devtools->shutdown();
      devtools.reset();
    }
    if (engine) {
      engine->stop();
      engine.reset();
    }
    for (auto& [id, sw] : secondary_windows) {
      gtk_window_set_child(sw, nullptr);
      gtk_window_destroy(sw);
    }
    secondary_windows.clear();
    window_ids.clear();
    active_overlays.clear();
    close_all_popup_menus();

    for (auto& [id, w] : views) {
      if (id == kRootNodeId) continue;
      if (overlay && gtk_widget_get_parent(w) == overlay) {
        gtk_overlay_remove_overlay(GTK_OVERLAY(overlay), w);
      } else if (gtk_widget_get_parent(w) != nullptr) {
        gtk_widget_unparent(w);
      }
      g_object_unref(w);
    }
    views.clear();
    if (render_cache) {
      render_cache->clear();
      render_cache.reset();
    }
    if (main_font_context_) {
      g_object_unref(main_font_context_);
      main_font_context_ = nullptr;
    }
    if (main_font_map_) {
      g_object_unref(main_font_map_);
      main_font_map_ = nullptr;
    }
    for (int fd : main_font_fds_) ::close(fd);
    main_font_fds_.clear();
    if (overlay_css) {
      if (GdkDisplay* display = gdk_display_get_default()) {
        gtk_style_context_remove_provider_for_display(display, GTK_STYLE_PROVIDER(overlay_css));
      }
      g_object_unref(overlay_css);
      overlay_css = nullptr;
    }
    overlay = nullptr;
    root_view = nullptr;
    error_box = nullptr;
    error_label = nullptr;
    primary_window = nullptr;
  }

  struct ErrorPayload {
    std::weak_ptr<State> state;
    std::string message;
  };

  static gboolean on_main_drain(gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    if (auto s = box->state.lock()) {
      s->drain_batches();
    }
    return G_SOURCE_REMOVE;
  }

  static gboolean on_main_error(gpointer user_data) {
    auto* payload = static_cast<ErrorPayload*>(user_data);
    if (auto s = payload->state.lock()) {
      s->show_error(payload->message);
    }
    delete payload;
    return G_SOURCE_REMOVE;
  }

  static gboolean on_reload_debounce(gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    if (auto s = box->state.lock()) {
      s->reload_debounce_id = 0;
      s->trigger_reload_from_disk();
    }
    return G_SOURCE_REMOVE;
  }

  static void on_file_changed(GFileMonitor*,
                              GFile*,
                              GFile*,
                              GFileMonitorEvent event_type,
                              gpointer user_data) {
    if (event_type != G_FILE_MONITOR_EVENT_CHANGED &&
        event_type != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT &&
        event_type != G_FILE_MONITOR_EVENT_CREATED &&
        event_type != G_FILE_MONITOR_EVENT_MOVED_IN) {
      return;
    }
    auto* box = static_cast<WeakBox*>(user_data);
    auto s = box ? box->state.lock() : nullptr;
    if (!s || !s->alive.load()) return;
    if (s->reload_debounce_id != 0) {
      g_source_remove(s->reload_debounce_id);
    }
    s->reload_debounce_id = g_timeout_add_full(
        G_PRIORITY_DEFAULT,
        60,
        &State::on_reload_debounce,
        new WeakBox{s->weak_from_this(), kInvalidNodeId},
        &State::destroy_weak_box);
  }

  static gboolean on_surface_key_pressed(GtkEventControllerKey* ctrl,
                                         guint keyval,
                                         guint,
                                         GdkModifierType mods,
                                         gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    auto s = box ? box->state.lock() : nullptr;
    if (!s || !s->alive.load()) return FALSE;

    if ((mods & GDK_CONTROL_MASK) && (keyval == GDK_KEY_r || keyval == GDK_KEY_R) &&
        !s->options.watch_path.empty()) {
      s->trigger_reload_from_disk();
      return TRUE;
    }

    if (keyval == GDK_KEY_F12 ||
        ((mods & GDK_CONTROL_MASK) && (mods & GDK_SHIFT_MASK) &&
         (keyval == GDK_KEY_i || keyval == GDK_KEY_I))) {
      if (!s->devtools) {
        s->devtools = std::make_unique<DevToolsOverlay>(
            s->overlay, GTK_WIDGET(s->root_view), s->engine.get());
      }
      bool open = !s->devtools->is_open();
      if (open && s->engine) s->engine->set_devtools_enabled(true);
      s->devtools->set_open(open);
      return TRUE;
    }
    if (keyval == GDK_KEY_Escape && s->devtools && s->devtools->is_picking()) {
      s->devtools->set_picking(false);
      return TRUE;
    }

    GtkWindow* win = s->primary_window;
    if (!win && s->root_view) {
      if (GtkRoot* r = gtk_widget_get_root(GTK_WIDGET(s->root_view)); r && GTK_IS_WINDOW(r)) {
        win = GTK_WINDOW(r);
      }
    }
    CppshView* focused_view = find_focused_view(win);
    if (focused_view && cppsh_view_get_kind(focused_view) == ViewKind::Native) {
      return FALSE;
    }
    if (focused_view && cppsh_view_get_kind(focused_view) == ViewKind::Input) {
      GdkEvent* gdk_ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
      std::string committed;
      if (!cppsh_view_filter_input_key(focused_view, gdk_ev, keyval, mods, committed)) {
        return TRUE;
      }
      if (s->engine) {
        KeyEvent kev = make_key_event(keyval, mods);
        if (!committed.empty()) kev.key = std::move(committed);
        s->engine->dispatch_key_down(cppsh_view_get_node_id(focused_view), std::move(kev));
      }
      return TRUE;
    }

    if (s->engine) {
      s->engine->dispatch_key_down(kInvalidNodeId, make_key_event(keyval, mods));
    }
    if (keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab) {
      return TRUE;
    }
    if (keyval == GDK_KEY_Escape && !s->active_overlays.empty()) {
      return TRUE;
    }
    return FALSE;
  }

  static void on_surface_key_released(GtkEventControllerKey*,
                                      guint keyval,
                                      guint,
                                      GdkModifierType mods,
                                      gpointer user_data) {
    auto* box = static_cast<WeakBox*>(user_data);
    auto s = box ? box->state.lock() : nullptr;
    if (!s || !s->alive.load() || !s->engine) return;
    s->engine->dispatch_key_up(kInvalidNodeId, make_key_event(keyval, mods));
  }
};

CppshSurface::CppshSurface(Options options, GtkApplication* app, GtkWindow* primary_window)
    : state_(std::make_shared<State>()) {
  state_->options = std::move(options);
  state_->app = app;
  state_->primary_window = primary_window;

  state_->overlay_css = gtk_css_provider_new();
  gtk_css_provider_load_from_string(state_->overlay_css, kErrorOverlayCss);
  if (GdkDisplay* display = gdk_display_get_default()) {
    gtk_style_context_add_provider_for_display(
        display, GTK_STYLE_PROVIDER(state_->overlay_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  }

  GtkWidget* overlay = gtk_overlay_new();
  gtk_widget_set_hexpand(overlay, TRUE);
  gtk_widget_set_vexpand(overlay, TRUE);
  state_->overlay = overlay;

  state_->render_cache->bundle = state_->options.bundle;
  if (state_->options.bundle && !state_->options.bundle->manifest().fonts.empty()) {
    // Isolated main-thread PangoFontMap (never mutate GTK's process-global font map).
    state_->main_font_map_ = pango_cairo_font_map_new();
    state_->main_font_context_ = pango_font_map_create_context(state_->main_font_map_);
    auto font_data = collect_bundle_fonts(*state_->options.bundle);
    if (register_font_bytes_on_pango_map(state_->main_font_map_, font_data, state_->main_font_fds_)) {
      state_->render_cache->font_context = state_->main_font_context_;
    }
  }
  CppshView* root = cppsh_view_new(kRootNodeId, ViewKind::View, state_->render_cache);
  state_->root_view = root;
  state_->views[kRootNodeId] = GTK_WIDGET(root);
  gtk_overlay_set_child(GTK_OVERLAY(overlay), GTK_WIDGET(root));

  // Dev error banner overlay
  GtkWidget* err_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_add_css_class(err_box, "cppsh-error-banner");
  gtk_widget_set_valign(err_box, GTK_ALIGN_END);
  gtk_widget_set_halign(err_box, GTK_ALIGN_FILL);
  gtk_widget_set_visible(err_box, FALSE);

  GtkWidget* err_title = gtk_label_new("JS Runtime Error (fix and save to reload, or Ctrl+R)");
  gtk_widget_add_css_class(err_title, "cppsh-error-title");
  gtk_label_set_xalign(GTK_LABEL(err_title), 0.0f);
  gtk_box_append(GTK_BOX(err_box), err_title);

  GtkWidget* err_label = gtk_label_new("");
  gtk_label_set_wrap(GTK_LABEL(err_label), TRUE);
  gtk_label_set_xalign(GTK_LABEL(err_label), 0.0f);
  gtk_label_set_selectable(GTK_LABEL(err_label), TRUE);
  gtk_box_append(GTK_BOX(err_box), err_label);

  state_->error_box = err_box;
  state_->error_label = err_label;
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), err_box);

  std::weak_ptr<State> weak_state = state_;

  // Safe key controller (weak_ptr + removed cleanly in shutdown)
  GtkEventController* key_ctrl = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
  g_signal_connect_data(key_ctrl,
                        "key-pressed",
                        G_CALLBACK(&State::on_surface_key_pressed),
                        new State::WeakBox{weak_state, kInvalidNodeId},
                        &State::delete_weak_box,
                        static_cast<GConnectFlags>(0));
  g_signal_connect_data(key_ctrl,
                        "key-released",
                        G_CALLBACK(&State::on_surface_key_released),
                        new State::WeakBox{weak_state, kInvalidNodeId},
                        &State::delete_weak_box,
                        static_cast<GConnectFlags>(0));
  GtkWidget* key_owner = primary_window ? GTK_WIDGET(primary_window) : overlay;
  gtk_widget_add_controller(key_owner, key_ctrl);
  state_->key_ctrl = key_ctrl;
  g_weak_ref_init(&state_->key_ctrl_owner_ref, key_owner);
  state_->has_key_ctrl_owner_ref = true;

  g_weak_ref_init(&state_->root_view_ref, root);
  state_->has_root_view_ref = true;

  // Surface-level pointer capture, <Input> drag, & text-selection controllers (removed cleanly in shutdown)
  state_->attach_surface_pointer_controllers(GTK_WIDGET(root), /*is_primary=*/true);

  cppsh_view_set_resize_callback(root, [weak_state](Size sz) {
    if (auto s = weak_state.lock(); s && s->alive.load() && s->engine) {
      s->engine->resize(sz);
    }
  });

  // Watch color scheme & fractional HiDPI scale factor
  if (GtkSettings* settings = gtk_settings_get_default()) {
    state_->theme_notify_id = g_signal_connect_data(
        settings,
        "notify::gtk-application-prefer-dark-theme",
        G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
          auto* b = static_cast<State::WeakBox*>(data);
          if (auto s = b->state.lock(); s && s->alive.load() && s->engine) {
            s->engine->set_color_scheme(detect_color_scheme());
          }
        }),
        new State::WeakBox{weak_state, kInvalidNodeId},
        &State::delete_weak_box,
        static_cast<GConnectFlags>(0));
  }

  state_->scale_notify_id = g_signal_connect_data(
      root,
      "notify::scale-factor",
      G_CALLBACK(+[](GObject* obj, GParamSpec*, gpointer data) {
        auto* b = static_cast<State::WeakBox*>(data);
        if (auto s = b->state.lock(); s && s->alive.load()) {
          auto* w = GTK_WIDGET(obj);
          double scale = static_cast<double>(gtk_widget_get_scale_factor(w));
          if (GtkNative* native = gtk_widget_get_native(w)) {
            if (GdkSurface* surf = gtk_native_get_surface(native)) {
              double frac = gdk_surface_get_scale(surf);
              if (frac > 0.0) scale = frac;
            }
          }
          s->propagate_scale_factor(static_cast<float>(scale));
        }
      }),
      new State::WeakBox{weak_state, kInvalidNodeId},
      &State::delete_weak_box,
      static_cast<GConnectFlags>(0));

  state_->map_notify_id = g_signal_connect_data(
      root,
      "map",
      G_CALLBACK(+[](GtkWidget* w, gpointer data) {
        auto* b = static_cast<State::WeakBox*>(data);
        if (auto s = b->state.lock(); s && s->alive.load()) {
          double scale = static_cast<double>(gtk_widget_get_scale_factor(w));
          if (GtkNative* native = gtk_widget_get_native(w)) {
            if (GdkSurface* surf = gtk_native_get_surface(native)) {
              double frac = gdk_surface_get_scale(surf);
              if (frac > 0.0) scale = frac;
              if (!s->has_surface_ref) {
                g_weak_ref_init(&s->surface_ref, surf);
                s->has_surface_ref = true;
                s->surface_scale_notify_id = g_signal_connect_data(
                    surf,
                    "notify::scale",
                    G_CALLBACK(+[](GObject* sobj, GParamSpec*, gpointer sdata) {
                      auto* sb = static_cast<State::WeakBox*>(sdata);
                      if (auto st = sb->state.lock(); st && st->alive.load()) {
                        double frac_scale = gdk_surface_get_scale(GDK_SURFACE(sobj));
                        if (frac_scale > 0.0) {
                          st->propagate_scale_factor(static_cast<float>(frac_scale));
                        }
                      }
                    }),
                    new State::WeakBox{s->weak_from_this(), kInvalidNodeId},
                    &State::delete_weak_box,
                    static_cast<GConnectFlags>(0));
              }
            }
          }
          s->propagate_scale_factor(static_cast<float>(scale));
        }
      }),
      new State::WeakBox{weak_state, kInvalidNodeId},
      &State::delete_weak_box,
      static_cast<GConnectFlags>(0));

  Engine::Config cfg;
  cfg.initial_viewport = state_->options.initial_viewport;
  cfg.initial_color_scheme = detect_color_scheme();
  cfg.initial_scale_factor = static_cast<float>(std::max(1, gtk_widget_get_scale_factor(GTK_WIDGET(root))));
  state_->current_scale_factor = cfg.initial_scale_factor;
  cfg.registry = state_->options.registry;
  cfg.storage_path = state_->options.storage_path;
  cfg.text_engine_factory = [bundle = state_->options.bundle]() {
    auto te = std::make_shared<PangoTextEngine>();
    if (bundle && !bundle->manifest().fonts.empty()) {
      te->register_fonts(collect_bundle_fonts(*bundle));
    }
    return te;
  };

  // Platform GTK 4 DesktopServices (per-Surface, zero global mutable singletons)
  LinuxDesktopHost desktop_host;
  desktop_host.is_alive = [weak_state]() -> bool {
    auto s = weak_state.lock();
    return s && s->alive.load();
  };
  desktop_host.resolve_window = [weak_state](const WindowActionRequest& req) -> GtkWindow* {
    auto s = weak_state.lock();
    if (!s || !s->alive.load()) return nullptr;
    return s->resolve_window_for_action(req);
  };
  desktop_host.get_application = [weak_state]() -> GtkApplication* {
    auto s = weak_state.lock();
    if (!s || !s->alive.load()) return nullptr;
    return s->app;
  };

  DesktopServices linux_desktop = make_linux_desktop_services(std::move(desktop_host));
  const auto& custom_desktop = state_->options.desktop_services;
  cfg.desktop_services.clipboard_write_text = custom_desktop.clipboard_write_text
                                                  ? custom_desktop.clipboard_write_text
                                                  : std::move(linux_desktop.clipboard_write_text);
  cfg.desktop_services.clipboard_read_text = custom_desktop.clipboard_read_text
                                                 ? custom_desktop.clipboard_read_text
                                                 : std::move(linux_desktop.clipboard_read_text);
  cfg.desktop_services.clipboard_write_image = custom_desktop.clipboard_write_image
                                                   ? custom_desktop.clipboard_write_image
                                                   : std::move(linux_desktop.clipboard_write_image);
  cfg.desktop_services.clipboard_read_image = custom_desktop.clipboard_read_image
                                                  ? custom_desktop.clipboard_read_image
                                                  : std::move(linux_desktop.clipboard_read_image);
  cfg.desktop_services.clipboard_probe = custom_desktop.clipboard_probe
                                             ? custom_desktop.clipboard_probe
                                             : std::move(linux_desktop.clipboard_probe);
  cfg.desktop_services.open_file_dialog = custom_desktop.open_file_dialog
                                              ? custom_desktop.open_file_dialog
                                              : std::move(linux_desktop.open_file_dialog);
  cfg.desktop_services.open_folder_dialog = custom_desktop.open_folder_dialog
                                                ? custom_desktop.open_folder_dialog
                                                : std::move(linux_desktop.open_folder_dialog);
  cfg.desktop_services.save_file_dialog = custom_desktop.save_file_dialog
                                              ? custom_desktop.save_file_dialog
                                              : std::move(linux_desktop.save_file_dialog);
  cfg.desktop_services.open_external = custom_desktop.open_external
                                           ? custom_desktop.open_external
                                           : std::move(linux_desktop.open_external);
  cfg.desktop_services.notify =
      custom_desktop.notify ? custom_desktop.notify : std::move(linux_desktop.notify);
  cfg.desktop_services.window_action = custom_desktop.window_action
                                           ? custom_desktop.window_action
                                           : std::move(linux_desktop.window_action);

  // Coalesced high-priority main-loop wakeup (ahead of GTK paint!)
  cfg.on_mount = [weak_state](MountBatch batch) {
    if (auto s = weak_state.lock()) {
      if (!s->alive.load()) return;
      {
        std::lock_guard lock(s->batch_mu);
        s->pending_batches.push_back(std::move(batch));
      }
      if (!s->drain_scheduled.exchange(true, std::memory_order_acq_rel)) {
        g_main_context_invoke_full(nullptr,
                                   G_PRIORITY_HIGH_IDLE,
                                   &State::on_main_drain,
                                   new State::WeakBox{weak_state, kInvalidNodeId},
                                   &State::destroy_weak_box);
      }
    }
  };
  cfg.on_error = [weak_state](std::string err) {
    std::fprintf(stderr, "[cppsh] JS error: %s\n", err.c_str());
    g_main_context_invoke(
        nullptr, &State::on_main_error, new State::ErrorPayload{weak_state, std::move(err)});
  };
  cfg.on_error_clear = [weak_state]() {
    g_main_context_invoke(nullptr, &State::on_main_error, new State::ErrorPayload{weak_state, ""});
  };
  cfg.on_snapshot = [weak_state](std::shared_ptr<const InspectionSnapshot> snap) {
    if (auto s = weak_state.lock()) {
      if (!s->alive.load()) return;
      {
        std::lock_guard lock(s->batch_mu);
        s->pending_snapshot = std::move(snap);
      }
      if (!s->drain_scheduled.exchange(true, std::memory_order_acq_rel)) {
        g_main_context_invoke_full(nullptr,
                                   G_PRIORITY_HIGH_IDLE,
                                   &State::on_main_drain,
                                   new State::WeakBox{weak_state, kInvalidNodeId},
                                   &State::destroy_weak_box);
      }
    }
  };

  state_->engine = std::make_unique<Engine>(std::move(cfg));
  if (state_->options.devtools_enabled) {
    state_->devtools = std::make_unique<DevToolsOverlay>(
        overlay, GTK_WIDGET(root), state_->engine.get());
    state_->engine->set_devtools_enabled(true);
    state_->devtools->set_open(true);
  }

  if (!state_->options.watch_path.empty()) {
    GFile* gfile = g_file_new_for_path(state_->options.watch_path.c_str());
    GError* merr = nullptr;
    state_->file_monitor = g_file_monitor_file(gfile, G_FILE_MONITOR_NONE, nullptr, &merr);
    g_object_unref(gfile);
    if (merr) {
      std::fprintf(stderr,
                   "[cppsh] failed to watch '%s': %s\n",
                   state_->options.watch_path.c_str(),
                   merr->message);
      g_error_free(merr);
    } else if (state_->file_monitor) {
      g_signal_connect_data(state_->file_monitor,
                            "changed",
                            G_CALLBACK(&State::on_file_changed),
                            new State::WeakBox{weak_state, kInvalidNodeId},
                            &State::delete_weak_box,
                            static_cast<GConnectFlags>(0));
    }
  }
}

CppshSurface::~CppshSurface() {
  shutdown();
}

GtkWidget* CppshSurface::widget() const noexcept {
  return state_ ? state_->overlay : nullptr;
}

void CppshSurface::load_module(std::string source, std::string filename) {
  if (state_ && state_->engine) {
    state_->engine->load_module(std::move(source), std::move(filename));
  }
}

void CppshSurface::reload_module(std::string source, std::string filename) {
  if (state_ && state_->engine) {
    state_->engine->reload_module(std::move(source), std::move(filename));
  }
}

void CppshSurface::reload_from_disk() {
  if (state_) state_->trigger_reload_from_disk();
}

void CppshSurface::shutdown() {
  if (state_) state_->shutdown();
}

Engine* CppshSurface::engine() const noexcept {
  return state_ ? state_->engine.get() : nullptr;
}

// ==================== Standalone LinuxApp runner ====================

namespace {

struct AppContext {
  LinuxAppOptions options;
  std::unique_ptr<CppshSurface> surface;
};

void on_window_destroy(GtkWidget*, gpointer user_data) {
  auto* app_ctx = static_cast<AppContext*>(user_data);
  if (app_ctx && app_ctx->surface) {
    app_ctx->surface->shutdown();
    app_ctx->surface.reset();
  }
}

void on_activate(GtkApplication* app, gpointer user_data) {
  auto* app_ctx = static_cast<AppContext*>(user_data);
  GtkWidget* window = gtk_application_window_new(app);
  gtk_window_set_title(GTK_WINDOW(window), app_ctx->options.title.c_str());
  gtk_window_set_default_size(GTK_WINDOW(window), app_ctx->options.width, app_ctx->options.height);

  CppshSurface::Options sopts;
  sopts.initial_viewport =
      Size{static_cast<float>(app_ctx->options.width), static_cast<float>(app_ctx->options.height)};
  sopts.registry = app_ctx->options.registry;
  sopts.native_widgets = app_ctx->options.native_widgets;
  sopts.bundle = app_ctx->options.bundle;
  sopts.watch_path = app_ctx->options.watch_path;
  sopts.storage_path = app_ctx->options.storage_path;
  sopts.devtools_enabled = app_ctx->options.devtools_enabled;

  app_ctx->surface = std::make_unique<CppshSurface>(std::move(sopts), app, GTK_WINDOW(window));
  gtk_window_set_child(GTK_WINDOW(window), app_ctx->surface->widget());
  app_ctx->surface->load_module(app_ctx->options.module_source, app_ctx->options.module_filename);

  g_signal_connect(window, "destroy", G_CALLBACK(on_window_destroy), app_ctx);
  gtk_window_present(GTK_WINDOW(window));

  if (app_ctx->options.exit_after_ms > 0) {
    g_timeout_add(
        static_cast<guint>(app_ctx->options.exit_after_ms),
        [](gpointer w) -> gboolean {
          gtk_window_close(GTK_WINDOW(w));
          return G_SOURCE_REMOVE;
        },
        window);
  }
}

}  // namespace

int run_linux_app(const LinuxAppOptions& options) {
  AppContext ctx{options, nullptr};
  GtkApplication* app = gtk_application_new(options.app_id.c_str(), G_APPLICATION_NON_UNIQUE);
  g_signal_connect(app, "activate", G_CALLBACK(on_activate), &ctx);
  int status = g_application_run(G_APPLICATION(app), 0, nullptr);
  if (ctx.surface) {
    ctx.surface->shutdown();
    ctx.surface.reset();
  }
  g_object_unref(app);
  return status;
}

}  // namespace cppsh::linux_platform
