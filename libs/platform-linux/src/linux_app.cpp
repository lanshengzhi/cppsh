#include "cppsh/platform/linux/linux_app.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/cppsh_view.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <atomic>
#include <cstdio>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>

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

struct SurfaceState {
  std::atomic<bool> alive{true};
  std::mutex batch_mu;
  std::deque<MountBatch> pending_batches;

  GtkWindow* window = nullptr;
  CppshView* root_view = nullptr;
  GtkWidget* error_box = nullptr;
  GtkWidget* error_label = nullptr;
  GtkCssProvider* overlay_css = nullptr;

  GFileMonitor* file_monitor = nullptr;
  guint reload_debounce_id = 0;
  std::string watch_path;

  std::unordered_map<NodeId, GtkWidget*> views;
  std::unique_ptr<Engine> engine;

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
    if (!alive.load() || watch_path.empty() || !engine) return;
    auto src = read_text_file(watch_path);
    if (!src.has_value() || src->empty()) return;
    std::fprintf(stderr, "[cppsh] hot reload: %s (%zu bytes)\n", watch_path.c_str(), src->size());
    engine->reload_module(std::move(*src), watch_path);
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
        if (GtkWidget* p = gtk_widget_get_parent(child)) {
          gtk_widget_unparent(child);
          gtk_widget_queue_allocate(p);
        }
      } else if (const auto* dst = std::get_if<MountDestroyView>(&item)) {
        auto cit = views.find(dst->id);
        if (cit == views.end()) continue;
        GtkWidget* w = cit->second;
        views.erase(cit);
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
      } else if (const auto* mask = std::get_if<MountSetEventMask>(&item)) {
        if (auto it = views.find(mask->id); it != views.end()) {
          ViewEventCallbacks cbs;
          cbs.on_press = [this](NodeId nid) {
            if (engine) engine->dispatch_press(nid);
          };
          cbs.on_change_text = [this](NodeId nid, std::string txt) {
            if (engine) engine->dispatch_change_text(nid, std::move(txt));
          };
          cbs.on_submit = [this](NodeId nid, std::string txt) {
            if (engine) engine->dispatch_submit(nid, std::move(txt));
          };
          cbs.on_scroll = [this](NodeId nid, Point offset) {
            if (engine) engine->dispatch_scroll(nid, offset);
          };
          cppsh_view_set_event_mask(CPPSH_VIEW(it->second), mask->mask, std::move(cbs));
        }
      } else if (const auto* title = std::get_if<MountSetWindowTitle>(&item)) {
        if (window) {
          gtk_window_set_title(window, title->title.c_str());
        }
      }
    }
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
    alive.store(false);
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
    for (auto& [id, w] : views) {
      if (id == kRootNodeId) continue;
      if (gtk_widget_get_parent(w) != nullptr) {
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
    root_view = nullptr;
    error_box = nullptr;
    error_label = nullptr;
    window = nullptr;
  }
};

struct AppContext {
  LinuxAppOptions options;
  std::shared_ptr<SurfaceState> surface;
};

struct DrainPayload {
  std::weak_ptr<SurfaceState> surface;
};

struct ErrorPayload {
  std::weak_ptr<SurfaceState> surface;
  std::string message;
};

gboolean on_main_drain(gpointer user_data) {
  auto* payload = static_cast<DrainPayload*>(user_data);
  if (auto s = payload->surface.lock()) {
    s->drain_batches();
  }
  delete payload;
  return G_SOURCE_REMOVE;
}

gboolean on_main_error(gpointer user_data) {
  auto* payload = static_cast<ErrorPayload*>(user_data);
  if (auto s = payload->surface.lock()) {
    s->show_error(payload->message);
  }
  delete payload;
  return G_SOURCE_REMOVE;
}

gboolean on_reload_debounce(gpointer user_data) {
  auto* s = static_cast<SurfaceState*>(user_data);
  s->reload_debounce_id = 0;
  s->trigger_reload_from_disk();
  return G_SOURCE_REMOVE;
}

void on_file_changed(GFileMonitor* /*monitor*/,
                     GFile* /*file*/,
                     GFile* /*other_file*/,
                     GFileMonitorEvent event_type,
                     gpointer user_data) {
  if (event_type != G_FILE_MONITOR_EVENT_CHANGED &&
      event_type != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT &&
      event_type != G_FILE_MONITOR_EVENT_CREATED &&
      event_type != G_FILE_MONITOR_EVENT_MOVED_IN) {
    return;
  }
  auto* s = static_cast<SurfaceState*>(user_data);
  if (!s->alive.load()) return;
  if (s->reload_debounce_id != 0) {
    g_source_remove(s->reload_debounce_id);
  }
  s->reload_debounce_id = g_timeout_add(60, on_reload_debounce, s);
}

gboolean on_key_pressed(GtkEventControllerKey* /*controller*/,
                        guint keyval,
                        guint /*keycode*/,
                        GdkModifierType state,
                        gpointer user_data) {
  auto* s = static_cast<SurfaceState*>(user_data);
  if ((state & GDK_CONTROL_MASK) && (keyval == GDK_KEY_r || keyval == GDK_KEY_R)) {
    s->trigger_reload_from_disk();
    return TRUE;
  }
  return FALSE;
}

void on_window_destroy(GtkWidget* /*widget*/, gpointer user_data) {
  auto* app_ctx = static_cast<AppContext*>(user_data);
  if (app_ctx && app_ctx->surface) {
    app_ctx->surface->shutdown();
  }
}

void on_activate(GtkApplication* app, gpointer user_data) {
  auto* app_ctx = static_cast<AppContext*>(user_data);
  auto surface = std::make_shared<SurfaceState>();
  surface->watch_path = app_ctx->options.watch_path;
  app_ctx->surface = surface;

  GtkWidget* window = gtk_application_window_new(app);
  gtk_window_set_title(GTK_WINDOW(window), app_ctx->options.title.c_str());
  gtk_window_set_default_size(GTK_WINDOW(window), app_ctx->options.width, app_ctx->options.height);
  surface->window = GTK_WINDOW(window);

  // Overlay CSS for dev error banner
  surface->overlay_css = gtk_css_provider_new();
  gtk_css_provider_load_from_string(surface->overlay_css, kErrorOverlayCss);
  if (GdkDisplay* display = gdk_display_get_default()) {
    gtk_style_context_add_provider_for_display(
        display, GTK_STYLE_PROVIDER(surface->overlay_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  }

  GtkWidget* overlay = gtk_overlay_new();
  CppshView* root = cppsh_view_new(kRootNodeId, ViewKind::View);
  surface->root_view = root;
  surface->views[kRootNodeId] = GTK_WIDGET(root);
  gtk_overlay_set_child(GTK_OVERLAY(overlay), GTK_WIDGET(root));

  // Dev error banner overlay (hidden unless a JS error occurs)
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

  surface->error_box = err_box;
  surface->error_label = err_label;
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), err_box);

  gtk_window_set_child(GTK_WINDOW(window), overlay);

  // Ctrl+R manual reload shortcut
  GtkEventController* key_ctrl = gtk_event_controller_key_new();
  g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_key_pressed), surface.get());
  gtk_widget_add_controller(window, key_ctrl);

  std::weak_ptr<SurfaceState> weak_surface = surface;
  cppsh_view_set_resize_callback(root, [weak_surface](Size sz) {
    if (auto s = weak_surface.lock(); s && s->engine) {
      s->engine->resize(sz);
    }
  });

  Engine::Config cfg;
  cfg.initial_viewport =
      Size{static_cast<float>(app_ctx->options.width), static_cast<float>(app_ctx->options.height)};
  cfg.text_engine_factory = []() { return std::make_shared<PangoTextEngine>(); };
  cfg.on_mount = [weak_surface](MountBatch batch) {
    if (auto s = weak_surface.lock()) {
      if (!s->alive.load()) return;
      {
        std::lock_guard lock(s->batch_mu);
        s->pending_batches.push_back(std::move(batch));
      }
      g_main_context_invoke(nullptr, on_main_drain, new DrainPayload{weak_surface});
    }
  };
  cfg.on_error = [weak_surface](std::string err) {
    std::fprintf(stderr, "[cppsh] JS error: %s\n", err.c_str());
    g_main_context_invoke(nullptr, on_main_error, new ErrorPayload{weak_surface, std::move(err)});
  };
  cfg.on_error_clear = [weak_surface]() {
    g_main_context_invoke(nullptr, on_main_error, new ErrorPayload{weak_surface, ""});
  };

  surface->engine = std::make_unique<Engine>(std::move(cfg));
  surface->engine->load_module(app_ctx->options.module_source, app_ctx->options.module_filename);

  // Optional inotify file watcher for live hot reload
  if (!surface->watch_path.empty()) {
    GFile* gfile = g_file_new_for_path(surface->watch_path.c_str());
    GError* merr = nullptr;
    surface->file_monitor = g_file_monitor_file(gfile, G_FILE_MONITOR_NONE, nullptr, &merr);
    g_object_unref(gfile);
    if (merr) {
      std::fprintf(stderr, "[cppsh] failed to watch '%s': %s\n", surface->watch_path.c_str(),
                   merr->message);
      g_error_free(merr);
    } else if (surface->file_monitor) {
      g_signal_connect(
          surface->file_monitor, "changed", G_CALLBACK(on_file_changed), surface.get());
    }
  }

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
