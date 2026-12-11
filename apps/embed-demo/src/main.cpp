#include "cppsh/core/extension.hpp"
#include "cppsh/platform/linux/linux_app.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

namespace {

std::optional<std::string> read_file(const std::string& path) {
  std::ifstream ifs(path, std::ios::in | std::ios::binary);
  if (!ifs) return std::nullopt;
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

int64_t fast_fib(int n) {
  if (n <= 1) return n;
  int64_t a = 0, b = 1;
  for (int i = 2; i <= n; ++i) {
    int64_t c = a + b;
    a = b;
    b = c;
  }
  return b;
}

std::shared_ptr<cppsh::NativeRegistry> create_host_registry() {
  auto reg = std::make_shared<cppsh::NativeRegistry>();
  reg->module("host/system")
      .fn("platformInfo",
          [](std::span<const cppsh::NativeValue>) -> cppsh::NativeValue {
            cppsh::NativeValue::Object obj;
            obj["os"] = "Linux";
            obj["engine"] = "cppsh (Modern C++23 + QuickJS-ng + GTK4)";
            obj["pid"] = static_cast<int>(getpid());
            return cppsh::NativeValue(std::move(obj));
          })
      .fn("fibonacci",
          [](std::span<const cppsh::NativeValue> args) -> cppsh::NativeValue {
            int n = args.empty() ? 0 : static_cast<int>(args[0].as_number(0));
            n = std::clamp(n, 0, 90);
            return cppsh::NativeValue(static_cast<double>(fast_fib(n)));
          })
      .async_fn("pingHost",
                [](std::span<const cppsh::NativeValue> args, cppsh::NativeAsyncCallback done) {
                  std::string msg = args.empty() ? "ping" : args[0].as_string();
                  std::thread([msg = std::move(msg), done = std::move(done)]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    cppsh::NativeValue::Object resp;
                    resp["reply"] = "C++ host echoed: " + msg;
                    resp["ok"] = true;
                    done(cppsh::NativeAsyncResult::resolve(cppsh::NativeValue(std::move(resp))));
                  }).detach();
                });
  return reg;
}

cppsh::linux_platform::NativeWidgetFactory create_native_scale_factory() {
  return [](cppsh::NodeId /*id*/,
            std::function<void(cppsh::NativeValue)> emit_event) -> cppsh::linux_platform::NativeWidgetHost {
    GtkWidget* scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 1.0);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);

    auto syncing = std::make_shared<bool>(false);
    struct ScaleCtx {
      std::shared_ptr<bool> syncing;
      std::function<void(cppsh::NativeValue)> emit;
    };
    auto* sctx = new ScaleCtx{syncing, std::move(emit_event)};
    g_signal_connect_data(
        scale,
        "value-changed",
        G_CALLBACK(+[](GtkRange* range, gpointer data) {
          auto* c = static_cast<ScaleCtx*>(data);
          if (*c->syncing) return;
          double v = gtk_range_get_value(range);
          cppsh::NativeValue::Object ev;
          ev["value"] = std::round(v);
          if (c->emit) c->emit(cppsh::NativeValue(std::move(ev)));
        }),
        sctx,
        [](gpointer data, GClosure*) { delete static_cast<ScaleCtx*>(data); },
        static_cast<GConnectFlags>(0));

    cppsh::linux_platform::NativeWidgetHost host;
    host.widget = scale;
    host.on_props = [scale, syncing](const std::unordered_map<std::string, cppsh::NativeValue>& props) {
      *syncing = true;
      double min_v = 0.0, max_v = 100.0;
      if (auto it = props.find("min"); it != props.end()) min_v = it->second.as_number(0.0);
      if (auto it = props.find("max"); it != props.end()) max_v = it->second.as_number(100.0);
      gtk_range_set_range(GTK_RANGE(scale), min_v, max_v);
      if (auto it = props.find("value"); it != props.end()) {
        double target = it->second.as_number(0.0);
        if (std::fabs(gtk_range_get_value(GTK_RANGE(scale)) - target) > 0.01) {
          gtk_range_set_value(GTK_RANGE(scale), target);
        }
      }
      *syncing = false;
    };
    return host;
  };
}

struct EmbedState {
  std::string file_path;
  std::string source;
  bool watch = false;
  int exit_after_ms = 0;
  std::unique_ptr<cppsh::linux_platform::CppshSurface> surface;
};

void on_activate(GtkApplication* app, gpointer user_data) {
  auto* st = static_cast<EmbedState*>(user_data);

  GtkWidget* window = gtk_application_window_new(app);
  gtk_window_set_title(GTK_WINDOW(window), "cppsh C++ Host Embedding Demo");
  gtk_window_set_default_size(GTK_WINDOW(window), 560, 700);

  // Native GTK 4 HeaderBar owned by the host C++ application!
  GtkWidget* header = gtk_header_bar_new();
  GtkWidget* reload_btn = gtk_button_new_with_label("Reload TSX");
  gtk_header_bar_pack_end(GTK_HEADER_BAR(header), reload_btn);
  gtk_window_set_titlebar(GTK_WINDOW(window), header);

  cppsh::linux_platform::CppshSurface::Options opts;
  opts.initial_viewport = cppsh::Size{560.0f, 650.0f};
  opts.registry = create_host_registry();
  opts.native_widgets["NativeScale"] = create_native_scale_factory();
  if (st->watch) {
    opts.watch_path = st->file_path;
  }

  st->surface = std::make_unique<cppsh::linux_platform::CppshSurface>(
      std::move(opts), app, GTK_WINDOW(window));
  gtk_window_set_child(GTK_WINDOW(window), st->surface->widget());
  st->surface->load_module(st->source, st->file_path);

  g_signal_connect(
      reload_btn,
      "clicked",
      G_CALLBACK(+[](GtkButton*, gpointer data) {
        auto* s = static_cast<EmbedState*>(data);
        if (s->surface) s->surface->reload_from_disk();
      }),
      st);

  g_signal_connect(
      window,
      "destroy",
      G_CALLBACK(+[](GtkWidget*, gpointer data) {
        auto* s = static_cast<EmbedState*>(data);
        if (s->surface) {
          s->surface->shutdown();
          s->surface.reset();
        }
      }),
      st);

  gtk_window_present(GTK_WINDOW(window));

  if (st->exit_after_ms > 0) {
    g_timeout_add(
        static_cast<guint>(st->exit_after_ms),
        [](gpointer w) -> gboolean {
          gtk_window_close(GTK_WINDOW(w));
          return G_SOURCE_REMOVE;
        },
        window);
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <bundle.js> [--watch] [--exit-after-ms N]\n", argv[0]);
    return 1;
  }

  EmbedState st;
  for (int i = 1; i < argc; ++i) {
    std::string_view arg = argv[i];
    if (arg == "--watch") {
      st.watch = true;
    } else if (arg == "--exit-after-ms" && i + 1 < argc) {
      st.exit_after_ms = std::atoi(argv[++i]);
    } else if (!arg.starts_with("-") && st.file_path.empty()) {
      st.file_path = std::string(arg);
    }
  }

  auto src = read_file(st.file_path);
  if (!src.has_value()) {
    std::fprintf(stderr, "Failed to read bundle: %s\n", st.file_path.c_str());
    return 1;
  }
  st.source = std::move(*src);

  GtkApplication* app = gtk_application_new("dev.cppsh.embed_demo", G_APPLICATION_NON_UNIQUE);
  g_signal_connect(app, "activate", G_CALLBACK(on_activate), &st);
  int rc = g_application_run(G_APPLICATION(app), 0, nullptr);
  if (st.surface) {
    st.surface->shutdown();
    st.surface.reset();
  }
  g_object_unref(app);
  return rc;
}
