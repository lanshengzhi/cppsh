#include "cppsh/platform/linux/linux_app.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/cppsh_view.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace cppsh::linux_platform {

namespace {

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
  const char* name = gdk_keyval_name(keyval);
  ev.key = name ? name : "";
  ev.ctrl = (state & GDK_CONTROL_MASK) != 0;
  ev.shift = (state & GDK_SHIFT_MASK) != 0;
  ev.alt = (state & GDK_ALT_MASK) != 0;
  ev.meta = (state & GDK_SUPER_MASK) != 0;
  return ev;
}

}  // namespace

struct CppshSurface::State {
  std::atomic<bool> alive{true};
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

  GFileMonitor* file_monitor = nullptr;
  guint reload_debounce_id = 0;

  NodeId primary_window_node = kInvalidNodeId;
  std::vector<NodeId> active_overlays;
  std::unordered_map<NodeId, GtkWidget*> views;
  std::unordered_map<NodeId, GtkWindow*> secondary_windows;
  Animator animator;
  guint anim_tick_id = 0;
  gint64 last_frame_time_us = 0;
  std::unique_ptr<Engine> engine;

  void apply_anim_updates(const std::vector<NodeAnimUpdate>& updates) {
    for (const auto& u : updates) {
      if (auto it = views.find(u.node_id); it != views.end()) {
        cppsh_view_set_anim_transform(CPPSH_VIEW(it->second), u.transform);
      }
    }
  }

  static gboolean on_anim_tick(GtkWidget*, GdkFrameClock* clock, gpointer user_data) {
    auto* s = static_cast<State*>(user_data);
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
          GTK_WIDGET(root_view), &State::on_anim_tick, this, nullptr);
    }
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

      cppsh_view_set_resize_callback(CPPSH_VIEW(view_w), [this, id](Size sz) {
        if (alive.load() && engine) engine->resize_window(id, sz);
      });

      struct CloseCtx {
        State* state;
        NodeId id;
      };
      auto* cctx = new CloseCtx{this, id};
      g_signal_connect_data(
          win,
          "close-request",
          G_CALLBACK(+[](GtkWindow* /*w*/, gpointer data) -> gboolean {
            auto* c = static_cast<CloseCtx*>(data);
            if (c->state && c->state->alive.load() && c->state->engine) {
              c->state->engine->dispatch_close(c->id);
            }
            return FALSE;
          }),
          cctx,
          [](gpointer data, GClosure*) { delete static_cast<CloseCtx*>(data); },
          static_cast<GConnectFlags>(0));

      // Key handler for secondary window
      GtkEventController* kctrl = gtk_event_controller_key_new();
      auto* kctx = new CloseCtx{this, id};
      g_signal_connect_data(
          kctrl,
          "key-pressed",
          G_CALLBACK(+[](GtkEventControllerKey*,
                         guint keyval,
                         guint,
                         GdkModifierType st,
                         gpointer data) -> gboolean {
            auto* c = static_cast<CloseCtx*>(data);
            if (c->state && c->state->alive.load() && c->state->engine) {
              c->state->engine->dispatch_key_down(c->id, make_key_event(keyval, st));
            }
            return FALSE;
          }),
          kctx,
          [](gpointer data, GClosure*) { delete static_cast<CloseCtx*>(data); },
          static_cast<GConnectFlags>(0));
      gtk_widget_add_controller(win, kctrl);

      secondary_windows[id] = GTK_WINDOW(win);
      gtk_window_present(GTK_WINDOW(win));
    } else {
      gtk_window_set_title(wit->second, wp.title.c_str());
    }
  }

  void apply_batch(const MountBatch& batch) {
    for (const auto& item : batch.items) {
      if (const auto* create = std::get_if<MountCreateView>(&item)) {
        CppshView* v = cppsh_view_new(create->id, create->kind);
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

        // Floating Overlay mounts directly into the window's GtkOverlay above all content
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

        // Secondary Window mounts into its own GtkWindow (handled in MountSetWindowProps)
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
        if (auto wit = secondary_windows.find(dst->id); wit != secondary_windows.end()) {
          GtkWindow* sw = wit->second;
          secondary_windows.erase(wit);
          gtk_window_set_child(sw, nullptr);
          gtk_window_destroy(sw);
        }
        if (primary_window_node == dst->id) {
          primary_window_node = kInvalidNodeId;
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
        }
      } else if (const auto* text = std::get_if<MountSetTextLayout>(&item)) {
        if (auto it = views.find(text->id); it != views.end()) {
          cppsh_view_set_text_layout(CPPSH_VIEW(it->second), text->layout);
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
      } else if (const auto* img = std::get_if<MountSetImageProps>(&item)) {
        if (auto it = views.find(img->id); it != views.end()) {
          cppsh_view_set_image_props(CPPSH_VIEW(it->second), img->props);
        }
      } else if (const auto* ov = std::get_if<MountSetOverlayProps>(&item)) {
        if (auto it = views.find(ov->id); it != views.end()) {
          cppsh_view_set_overlay_props(CPPSH_VIEW(it->second), ov->props);
        }
      } else if (const auto* wp = std::get_if<MountSetWindowProps>(&item)) {
        if (wp->props.is_primary) {
          primary_window_node = wp->id;
          if (!wp->props.title.empty()) {
            if (primary_window) gtk_window_set_title(primary_window, wp->props.title.c_str());
            if (options.on_title_change) options.on_title_change(wp->props.title);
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
              auto host = fit->second(nid, [this, nid](NativeValue payload) {
                if (alive.load() && engine) {
                  engine->dispatch_native_event(nid, std::move(payload));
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
          cbs.on_press = [this](NodeId nid) {
            if (alive.load() && engine) engine->dispatch_press(nid);
          };
          cbs.on_change_text = [this](NodeId nid, std::string txt) {
            if (alive.load() && engine) engine->dispatch_change_text(nid, std::move(txt));
          };
          cbs.on_submit = [this](NodeId nid, std::string txt) {
            if (alive.load() && engine) engine->dispatch_submit(nid, std::move(txt));
          };
          cbs.on_scroll = [this](NodeId nid, ScrollMetrics metrics) {
            if (alive.load() && engine) engine->dispatch_scroll(nid, metrics);
          };
          cbs.on_dismiss = [this](NodeId nid) {
            if (alive.load() && engine) engine->dispatch_dismiss(nid);
          };
          cppsh_view_set_event_mask(CPPSH_VIEW(it->second), mask->mask, std::move(cbs));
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
      }
    }

    auto immediate = animator.flush_dirty();
    apply_anim_updates(immediate);
    ensure_anim_tick();
  }

  void drain_batches() {
    if (!alive.load()) return;
    std::deque<MountBatch> local;
    {
      std::lock_guard lock(batch_mu);
      local.swap(pending_batches);
    }
    for (const auto& b : local) {
      apply_batch(b);
    }
  }

  void shutdown() {
    if (!alive.exchange(false)) return;
    if (anim_tick_id != 0 && root_view) {
      gtk_widget_remove_tick_callback(GTK_WIDGET(root_view), anim_tick_id);
      anim_tick_id = 0;
    }
    animator.clear();
    if (reload_debounce_id != 0) {
      g_source_remove(reload_debounce_id);
      reload_debounce_id = 0;
    }
    if (file_monitor) {
      g_file_monitor_cancel(file_monitor);
      g_object_unref(file_monitor);
      file_monitor = nullptr;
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
    active_overlays.clear();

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
  struct DrainPayload {
    std::weak_ptr<State> state;
  };

  struct ErrorPayload {
    std::weak_ptr<State> state;
    std::string message;
  };

  static gboolean on_main_drain(gpointer user_data) {
    auto* payload = static_cast<DrainPayload*>(user_data);
    if (auto s = payload->state.lock()) {
      s->drain_batches();
    }
    delete payload;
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
    auto* s = static_cast<State*>(user_data);
    s->reload_debounce_id = 0;
    s->trigger_reload_from_disk();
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
    auto* s = static_cast<State*>(user_data);
    if (!s->alive.load()) return;
    if (s->reload_debounce_id != 0) {
      g_source_remove(s->reload_debounce_id);
    }
    s->reload_debounce_id = g_timeout_add(60, &State::on_reload_debounce, s);
  }

  static gboolean on_surface_key_pressed(GtkEventControllerKey*,
                                         guint keyval,
                                         guint,
                                         GdkModifierType mods,
                                         gpointer user_data) {
    auto* s = static_cast<State*>(user_data);
    if (!s || !s->alive.load()) return FALSE;

    if ((mods & GDK_CONTROL_MASK) && (keyval == GDK_KEY_r || keyval == GDK_KEY_R)) {
      s->trigger_reload_from_disk();
      return TRUE;
    }
    if (keyval == GDK_KEY_Escape && !s->active_overlays.empty()) {
      NodeId top_overlay = s->active_overlays.back();
      if (s->engine) s->engine->dispatch_dismiss(top_overlay);
      return TRUE;
    }
    if (s->primary_window_node != kInvalidNodeId && s->engine) {
      s->engine->dispatch_key_down(s->primary_window_node, make_key_event(keyval, mods));
    }
    return FALSE;
  }
};

namespace {

struct ClipboardWritePayload {
  std::string text;
  std::function<void(NativeAsyncResult)> done;
};

struct ClipboardReadPayload {
  std::function<void(NativeAsyncResult)> done;
};

}  // namespace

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

  CppshView* root = cppsh_view_new(kRootNodeId, ViewKind::View);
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

  // Key controller attached on primary window if present, else on overlay
  GtkEventController* key_ctrl = gtk_event_controller_key_new();
  g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(&State::on_surface_key_pressed), state_.get());
  gtk_widget_add_controller(primary_window ? GTK_WIDGET(primary_window) : overlay, key_ctrl);

  std::weak_ptr<State> weak_state = state_;
  cppsh_view_set_resize_callback(root, [weak_state](Size sz) {
    if (auto s = weak_state.lock(); s && s->engine) {
      s->engine->resize(sz);
    }
  });

  Engine::Config cfg;
  cfg.initial_viewport = state_->options.initial_viewport;
  cfg.registry = state_->options.registry;
  cfg.text_engine_factory = []() { return std::make_shared<PangoTextEngine>(); };

  // Platform GdkClipboard backend
  cfg.clipboard.write_text = [](std::string text, std::function<void(NativeAsyncResult)> done) {
    auto* p = new ClipboardWritePayload{std::move(text), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* pl = static_cast<ClipboardWritePayload*>(data);
          if (GdkDisplay* dpy = gdk_display_get_default()) {
            if (GdkClipboard* cb = gdk_display_get_clipboard(dpy)) {
              gdk_clipboard_set_text(cb, pl->text.c_str());
            }
          }
          if (pl->done) pl->done(NativeAsyncResult::resolve(NativeValue(nullptr)));
          delete pl;
          return G_SOURCE_REMOVE;
        },
        p);
  };
  cfg.clipboard.read_text = [](std::function<void(NativeAsyncResult)> done) {
    auto* p = new ClipboardReadPayload{std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* pl = static_cast<ClipboardReadPayload*>(data);
          GdkDisplay* dpy = gdk_display_get_default();
          GdkClipboard* cb = dpy ? gdk_display_get_clipboard(dpy) : nullptr;
          if (!cb) {
            if (pl->done) pl->done(NativeAsyncResult::resolve(NativeValue("")));
            delete pl;
            return G_SOURCE_REMOVE;
          }
          gdk_clipboard_read_text_async(
              cb,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                auto* rpl = static_cast<ClipboardReadPayload*>(user_data);
                GError* err = nullptr;
                char* txt = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, &err);
                if (err) {
                  std::string msg = err->message ? err->message : "clipboard read failed";
                  g_error_free(err);
                  if (rpl->done) rpl->done(NativeAsyncResult::resolve(NativeValue("")));
                } else {
                  std::string out = txt ? txt : "";
                  g_free(txt);
                  if (rpl->done) rpl->done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                }
                delete rpl;
              },
              pl);
          return G_SOURCE_REMOVE;
        },
        p);
  };

  cfg.on_mount = [weak_state](MountBatch batch) {
    if (auto s = weak_state.lock()) {
      if (!s->alive.load()) return;
      {
        std::lock_guard lock(s->batch_mu);
        s->pending_batches.push_back(std::move(batch));
      }
      g_main_context_invoke(nullptr, &State::on_main_drain, new State::DrainPayload{weak_state});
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

  state_->engine = std::make_unique<Engine>(std::move(cfg));

  if (!state_->options.watch_path.empty()) {
    GFile* gfile = g_file_new_for_path(state_->options.watch_path.c_str());
    GError* merr = nullptr;
    state_->file_monitor = g_file_monitor_file(gfile, G_FILE_MONITOR_NONE, nullptr, &merr);
    g_object_unref(gfile);
    if (merr) {
      std::fprintf(stderr, "[cppsh] failed to watch '%s': %s\n",
                   state_->options.watch_path.c_str(), merr->message);
      g_error_free(merr);
    } else if (state_->file_monitor) {
      g_signal_connect(
          state_->file_monitor, "changed", G_CALLBACK(&State::on_file_changed), state_.get());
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
  sopts.watch_path = app_ctx->options.watch_path;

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
