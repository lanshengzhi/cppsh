#include "ade_host.hpp"
#if CPPSH_ADE_HAS_TERMINAL
#include "terminal_session.hpp"
#include "terminal_widget.hpp"
#endif
#include "cppsh/engine/bundle.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/engine/test_runner.hpp"
#include "cppsh/js/runtime.hpp"
#include "cppsh/platform/linux/linux_app.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <gtk/gtk.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace cppsh::ade {

extern const uint8_t kEmbeddedAdeBundle[];
extern const std::size_t kEmbeddedAdeBundleSize;

}  // namespace cppsh::ade

namespace {

std::optional<std::string> read_binary_file(const std::filesystem::path& path) {
  std::ifstream ifs(path, std::ios::in | std::ios::binary);
  if (!ifs) return std::nullopt;
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

std::filesystem::path executable_dir() {
  std::error_code ec;
  auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec) return {};
  return exe.parent_path();
}

std::optional<std::filesystem::path> find_repo_root() {
  std::vector<std::filesystem::path> candidates;
  std::error_code ec;
  candidates.push_back(std::filesystem::current_path(ec));
  auto exe_dir = executable_dir();
  for (auto p = exe_dir; !p.empty() && p.has_parent_path(); p = p.parent_path()) {
    candidates.push_back(p);
    if (p == p.parent_path()) break;
  }
  for (const auto& c : candidates) {
    if (std::filesystem::exists(c / "tools" / "compiler" / "compile.ts", ec) ||
        std::filesystem::exists(c / "examples" / "ade" / "dist", ec)) {
      return c;
    }
  }
  return std::nullopt;
}

void print_usage(const char* argv0) {
  std::fprintf(
      stderr,
      "Usage: %s [--pike-bin <path>] [--daemon-socket <path>] [--dev <entry.tsx|js>]\n"
      "          [--bundle <app.js|app.qjsb>] [--storage-path <path>] [--width N] [--height N] [--title STR]\n"
      "          [--test <suite.js|suite.qjsb> [--real-text] [--json]] [--verbose] [--exit-after-ms N]\n",
      argv0);
}

struct DevCompileResult {
  bool ok = false;
  std::filesystem::path output_path;
  std::string error;
};

DevCompileResult compile_dev_entry(const std::filesystem::path& entry,
                                   const std::optional<std::filesystem::path>& repo_root) {
  DevCompileResult res;
  std::filesystem::path out_dir = entry.parent_path() / "dist";
  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  res.output_path = out_dir / (entry.stem().string() + ".dev.js");

  std::vector<std::string> argv = {
      "bun",
      "run",
      repo_root ? (*repo_root / "tools" / "compiler" / "compile.ts").string()
                : "tools/compiler/compile.ts",
      entry.string(),
      "-o",
      res.output_path.string(),
      "--external",
      "host/pike",
      "--external",
      "host/git",
      "--external",
      "host/fs",
  };
  std::vector<gchar*> raw_argv;
  for (auto& s : argv) raw_argv.push_back(s.data());
  raw_argv.push_back(nullptr);

  gchar* stdout_buf = nullptr;
  gchar* stderr_buf = nullptr;
  gint exit_status = 0;
  GError* err = nullptr;
  gboolean spawned = g_spawn_sync(nullptr,
                                  raw_argv.data(),
                                  nullptr,
                                  static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH),
                                  nullptr,
                                  nullptr,
                                  &stdout_buf,
                                  &stderr_buf,
                                  &exit_status,
                                  &err);
  if (stdout_buf) g_free(stdout_buf);
  if (!spawned) {
    res.error = err ? err->message : "failed to spawn bun compiler";
    if (err) g_error_free(err);
    g_free(stderr_buf);
    return res;
  }
  if (!g_spawn_check_wait_status(exit_status, nullptr)) {
    res.error = (stderr_buf && *stderr_buf) ? stderr_buf : "TSX dev compilation failed";
    g_free(stderr_buf);
    return res;
  }
  g_free(stderr_buf);
  res.ok = true;
  return res;
}

struct StartupProbe {
  GWeakRef win_ref{};
  cppsh::Engine* engine = nullptr;
  cppsh::ade::HostOptions host_opts;

  StartupProbe(GtkWindow* win, cppsh::Engine* e, cppsh::ade::HostOptions opts)
      : engine(e), host_opts(std::move(opts)) {
    g_weak_ref_init(&win_ref, win);
  }
  ~StartupProbe() { g_weak_ref_clear(&win_ref); }
};

void emit_startup_status(StartupProbe* probe) {
  if (!probe || !probe->engine) return;
  // GWeakRef guards against teardown when --exit-after-ms fires before this probe.
  auto* win = g_weak_ref_get(&probe->win_ref);
  if (!win) return;
  g_object_unref(win);
  // Exercises Engine::emit_host_event -> NativeRegistry `on()` bridge on startup.
  probe->engine->emit_host_event(
      "host/pike", "daemon_status", cppsh::ade::make_daemon_status(probe->host_opts));
}

struct AdeAppState {
  cppsh::ade::HostOptions host_opts;
  std::shared_ptr<cppsh::ade::PikeHost> pike_host;
  std::shared_ptr<cppsh::ade::FsHost> fs_host;
#if CPPSH_ADE_HAS_TERMINAL
  std::shared_ptr<cppsh::ade::TerminalManager> terminal_manager;
#endif
  std::string module_source;
  std::string module_filename;
  std::string watch_path;
  std::string storage_path;
  std::string title = "cppsh ADE (Pike Edition)";
  int width = 1260;
  int height = 800;
  int exit_after_ms = 0;
  bool verbose = false;
  std::shared_ptr<const cppsh::Bundle> bundle;
  std::unique_ptr<cppsh::linux_platform::CppshSurface> surface;
};

void shutdown_host(AdeAppState* state) {
  if (!state) return;
  if (state->fs_host) {
    state->fs_host->set_engine(nullptr);
    state->fs_host->shutdown();
  }
  if (state->pike_host) {
    state->pike_host->set_engine(nullptr);
    state->pike_host->shutdown();
  }
#if CPPSH_ADE_HAS_TERMINAL
  if (state->terminal_manager) {
    state->terminal_manager->set_engine(nullptr);
    state->terminal_manager->shutdown_all();
  }
#endif
  if (state->surface) {
    state->surface->shutdown();
    state->surface.reset();
  }
}

void on_window_destroy(GtkWidget*, gpointer user_data) {
  shutdown_host(static_cast<AdeAppState*>(user_data));
}

std::shared_ptr<cppsh::NativeRegistry> build_ade_registry(
    const cppsh::ade::HostOptions& host_opts,
    std::shared_ptr<cppsh::ade::PikeHost> pike_host,
    std::shared_ptr<cppsh::ade::FsHost> fs_host,
    std::shared_ptr<cppsh::ade::TerminalManager> terminal_manager = nullptr) {
  auto registry = std::make_shared<cppsh::NativeRegistry>();
  cppsh::ade::register_host_pike(*registry, std::move(pike_host));
  cppsh::ade::register_host_git(*registry, host_opts);
  cppsh::ade::register_host_fs(*registry, std::move(fs_host));
#if CPPSH_ADE_HAS_TERMINAL
  if (terminal_manager) cppsh::ade::register_host_terminal(*registry, std::move(terminal_manager));
#endif
  return registry;
}

void on_activate(GtkApplication* app, gpointer user_data) {
  auto* state = static_cast<AdeAppState*>(user_data);
  GtkWidget* window = gtk_application_window_new(app);
  gtk_window_set_title(GTK_WINDOW(window), state->title.c_str());
  gtk_window_set_default_size(GTK_WINDOW(window), state->width, state->height);

  auto registry = build_ade_registry(state->host_opts, state->pike_host, state->fs_host,
                                     state->terminal_manager);

  cppsh::linux_platform::CppshSurface::Options sopts;
  sopts.initial_viewport =
      cppsh::Size{static_cast<float>(state->width), static_cast<float>(state->height)};
  sopts.registry = std::move(registry);
#if CPPSH_ADE_HAS_TERMINAL
  sopts.native_widgets["terminal"] =
      cppsh::ade::create_terminal_widget_factory(state->terminal_manager);
#endif
  sopts.watch_path = state->watch_path;
  sopts.storage_path = state->storage_path;
  sopts.bundle = state->bundle;

  state->surface = std::make_unique<cppsh::linux_platform::CppshSurface>(
      std::move(sopts), app, GTK_WINDOW(window));
  state->pike_host->set_engine(state->surface->engine());
  state->fs_host->set_engine(state->surface->engine());
#if CPPSH_ADE_HAS_TERMINAL
  state->terminal_manager->set_engine(state->surface->engine());
#endif
  gtk_window_set_child(GTK_WINDOW(window), state->surface->widget());
  state->surface->load_module(state->module_source, state->module_filename);

  g_signal_connect(window, "destroy", G_CALLBACK(on_window_destroy), state);
  gtk_window_present(GTK_WINDOW(window));

  // Emit an initial host/pike status event once the window & JS module are live.
  auto probe = std::make_unique<StartupProbe>(
      GTK_WINDOW(window), state->surface->engine(), state->host_opts);
  g_timeout_add_full(
      G_PRIORITY_DEFAULT,
      50,
      [](gpointer data) -> gboolean {
        auto* p = static_cast<StartupProbe*>(data);
        emit_startup_status(p);
        return G_SOURCE_REMOVE;
      },
      probe.get(),
      [](gpointer data) { delete static_cast<StartupProbe*>(data); });
  (void)probe.release();

  if (state->exit_after_ms > 0) {
    g_timeout_add(
        static_cast<guint>(state->exit_after_ms),
        [](gpointer w) -> gboolean {
          gtk_window_close(GTK_WINDOW(w));
          return G_SOURCE_REMOVE;
        },
        window);
  }
}

}  // namespace

int main(int argc, char** argv) {
  cppsh::ade::HostOptions host_opts;
  if (const char* env_bin = std::getenv("PIKE_BIN"); env_bin && *env_bin != '\0') {
    host_opts.pike_bin = env_bin;
  }
  if (const char* env_sock = std::getenv("PIKE_DAEMON_SOCKET"); env_sock && *env_sock != '\0') {
    host_opts.daemon_socket = env_sock;
    host_opts.external_daemon = true;
  }

  std::string dev_entry;
  std::string bundle_path;
  std::string test_bundle;
  bool test_real_text = false;
  bool test_json = false;
  std::string storage_path =
      (std::filesystem::path(g_get_user_data_dir()) / "cppsh-ade" / "ui.kv").string();
  std::string title = "cppsh ADE (Pike Edition)";
  int width = 1260;
  int height = 800;
  int exit_after_ms = 0;
  bool verbose = false;

  for (int i = 1; i < argc; ++i) {
    std::string_view arg = argv[i];
    auto require_value = [&](const char* flag) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "Missing value for %s\n", flag);
        std::exit(1);
      }
      return argv[++i];
    };
    if (arg == "--pike-bin") {
      host_opts.pike_bin = require_value("--pike-bin");
    } else if (arg == "--daemon-socket") {
      host_opts.daemon_socket = require_value("--daemon-socket");
      host_opts.external_daemon = true;
    } else if (arg == "--dev") {
      dev_entry = require_value("--dev");
    } else if (arg == "--bundle") {
      bundle_path = require_value("--bundle");
    } else if (arg == "--test") {
      test_bundle = require_value("--test");
    } else if (arg == "--real-text") {
      test_real_text = true;
    } else if (arg == "--json") {
      test_json = true;
    } else if (arg == "--storage-path") {
      storage_path = require_value("--storage-path");
    } else if (arg == "--width") {
      width = std::atoi(require_value("--width"));
    } else if (arg == "--height") {
      height = std::atoi(require_value("--height"));
    } else if (arg == "--title") {
      title = require_value("--title");
    } else if (arg == "--exit-after-ms") {
      exit_after_ms = std::atoi(require_value("--exit-after-ms"));
    } else if (arg == "--verbose" || arg == "-v") {
      verbose = true;
    } else if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      return 0;
    } else {
      std::fprintf(stderr, "Unknown argument: %s\n", argv[i]);
      print_usage(argv[0]);
      return 1;
    }
  }

  if (!test_bundle.empty()) {
    auto src = read_binary_file(test_bundle);
    if (!src.has_value()) {
      std::fprintf(stderr, "[cppsh-ade] failed to read test bundle: %s\n", test_bundle.c_str());
      return 1;
    }
    auto test_pike_host = std::make_shared<cppsh::ade::PikeHost>(host_opts);
    auto test_opts = host_opts;
    test_opts.worker_pool = test_pike_host->worker_pool();
    auto registry = build_ade_registry(
        test_opts,
        std::move(test_pike_host),
        std::make_shared<cppsh::ade::FsHost>(test_opts),
#if CPPSH_ADE_HAS_TERMINAL
        std::make_shared<cppsh::ade::TerminalManager>()
#else
        nullptr
#endif
    );
    cppsh::HeadlessTestOptions topts;
    topts.viewport = cppsh::Size{static_cast<float>(width), static_cast<float>(height)};
    topts.registry = std::move(registry);
    if (test_real_text) {
      topts.text_engine = std::make_shared<cppsh::linux_platform::PangoTextEngine>();
    }
    auto report = cppsh::run_headless_tests(*src, test_bundle, std::move(topts));
    if (!report.load_ok) {
      std::fprintf(stderr, "[cppsh-ade test] load error: %s\n", report.load_error.c_str());
      return 1;
    }
    cppsh::print_test_report("cppsh-ade test", report, test_json, verbose);
    return report.summary.failed == 0 ? 0 : 1;
  }

  auto repo_root = find_repo_root();
  std::string module_source;
  std::string module_filename;
  std::string watch_path;
  std::shared_ptr<const cppsh::Bundle> state_bundle;

  if (!dev_entry.empty()) {
    std::filesystem::path entry(dev_entry);
    std::string ext = entry.extension().string();
    if (ext == ".tsx" || ext == ".jsx" || ext == ".ts") {
      auto compiled = compile_dev_entry(entry, repo_root);
      if (!compiled.ok) {
        std::fprintf(stderr, "[cppsh-ade] dev compile error: %s\n", compiled.error.c_str());
        return 1;
      }
      auto src = read_binary_file(compiled.output_path);
      if (!src.has_value()) {
        std::fprintf(stderr,
                     "[cppsh-ade] failed to read compiled dev bundle: %s\n",
                     compiled.output_path.c_str());
        return 1;
      }
      module_source = std::move(*src);
      module_filename = compiled.output_path.string();
      watch_path = module_filename;
    } else {
      auto src = read_binary_file(entry);
      if (!src.has_value()) {
        std::fprintf(stderr, "[cppsh-ade] failed to read dev entry: %s\n", entry.c_str());
        return 1;
      }
      module_source = std::move(*src);
      module_filename = entry.string();
      if (ext != ".qjsb") watch_path = module_filename;
    }
  } else {
    std::vector<std::filesystem::path> bundle_candidates;
    if (!bundle_path.empty()) {
      bundle_candidates.emplace_back(bundle_path);
    } else {
      std::error_code ec;
      auto cwd = std::filesystem::current_path(ec);
      bundle_candidates.push_back(cwd / "examples" / "ade" / "dist");
      bundle_candidates.push_back(cwd / "dist");
      if (repo_root) {
        bundle_candidates.push_back(*repo_root / "examples" / "ade" / "dist");
      }
    }

    bool found = false;
    for (const auto& base : bundle_candidates) {
      for (const char* name : {"app.qjsb", "App.qjsb", "app.js", "App.js"}) {
        auto candidate = std::filesystem::is_directory(base) ? (base / name) : base;
        if (auto src = read_binary_file(candidate)) {
          module_source = std::move(*src);
          module_filename = candidate.string();
          found = true;
          break;
        }
        if (!bundle_path.empty()) break;
      }
      if (found) break;
    }

    if (!found) {
      if (cppsh::ade::kEmbeddedAdeBundleSize > 0) {
        auto parsed = cppsh::Bundle::from_memory(std::span<const uint8_t>(
            cppsh::ade::kEmbeddedAdeBundle, cppsh::ade::kEmbeddedAdeBundleSize));
        if (!parsed.has_value()) {
          std::fprintf(stderr, "[cppsh-ade] embedded Bundle is corrupt or truncated\n");
          return 1;
        }
        auto bc = parsed->entry_bytes(parsed->manifest().entry);
        if (!bc.has_value()) {
          std::fprintf(stderr, "[cppsh-ade] embedded Bundle entry '%s' not found\n",
                       parsed->manifest().entry.c_str());
          return 1;
        }
        module_source.assign(reinterpret_cast<const char*>(bc->data()), bc->size());
        state_bundle = std::make_shared<cppsh::Bundle>(std::move(*parsed));
        module_filename = "asset://" + state_bundle->manifest().entry;
      } else {
        std::fprintf(
            stderr,
            "[cppsh-ade] no ADE bundle found. Compile examples/ade/App.tsx or pass --dev <entry>.\n");
        return 1;
      }
    }
  }

  if (verbose) {
    std::fprintf(stderr,
                 "[cppsh-ade] loading %s (%zu bytes), pike=%s socket=%s\n",
                 module_filename.c_str(),
                 module_source.size(),
                 cppsh::ade::resolve_pike_binary(host_opts).c_str(),
                 host_opts.daemon_socket.empty() ? cppsh::ade::default_daemon_socket_path().c_str()
                                                 : host_opts.daemon_socket.c_str());
  }

  AdeAppState state;
  state.host_opts = std::move(host_opts);
  state.pike_host = std::make_shared<cppsh::ade::PikeHost>(state.host_opts);
  state.host_opts.worker_pool = state.pike_host->worker_pool();
  state.fs_host = std::make_shared<cppsh::ade::FsHost>(state.host_opts);
#if CPPSH_ADE_HAS_TERMINAL
  state.terminal_manager = std::make_shared<cppsh::ade::TerminalManager>();
#endif
  state.module_source = std::move(module_source);
  state.module_filename = std::move(module_filename);
  state.bundle = std::move(state_bundle);
  state.watch_path = std::move(watch_path);
  state.storage_path = std::move(storage_path);
  state.title = std::move(title);
  state.width = width;
  state.height = height;
  state.exit_after_ms = exit_after_ms;
  state.verbose = verbose;

  GtkApplication* app = gtk_application_new("dev.cppsh.ade", G_APPLICATION_NON_UNIQUE);
  g_signal_connect(app, "activate", G_CALLBACK(on_activate), &state);
  int rc = g_application_run(G_APPLICATION(app), 0, nullptr);
  shutdown_host(&state);
  g_object_unref(app);
  return rc;
}
