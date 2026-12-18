#pragma once

#include "cppsh/core/extension.hpp"
#include "cppsh/core/types.hpp"
#include "cppsh/engine/desktop_services.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

namespace cppsh {
class Bundle;
class Engine;
}

namespace cppsh::linux_platform {

// Result returned by a host-registered native GTK widget factory.
struct NativeWidgetHost {
  GtkWidget* widget = nullptr;
  std::function<void(const std::unordered_map<std::string, NativeValue>&)> on_props;
};

using NativeWidgetFactory = std::function<NativeWidgetHost(
    NodeId node_id, std::function<void(NativeValue)> emit_event)>;

// Embeddable GTK 4 surface running a dual-thread cppsh Engine.
// Host C++ apps can embed `surface.widget()` inside any GtkBox / GtkPaned / GtkWindow
// and expose custom C++ modules & native GTK widgets to TSX.
class CppshSurface {
 public:
  struct Options {
    Size initial_viewport{480.0f, 680.0f};
    std::shared_ptr<const NativeRegistry> registry;
    std::unordered_map<std::string, NativeWidgetFactory> native_widgets;
    std::shared_ptr<const cppsh::Bundle> bundle;
    std::string watch_path;
    std::string storage_path;
    std::function<void(std::string)> on_title_change;
    DesktopServices desktop_services;
    bool devtools_enabled = false;
  };

  explicit CppshSurface(Options options,
                        GtkApplication* app = nullptr,
                        GtkWindow* primary_window = nullptr);
  ~CppshSurface();

  CppshSurface(const CppshSurface&) = delete;
  CppshSurface& operator=(const CppshSurface&) = delete;

  // Returns the root GTK widget (GtkOverlay) to embed in a window or parent container.
  [[nodiscard]] GtkWidget* widget() const noexcept;

  void load_module(std::string source, std::string filename = "app.js");
  void reload_module(std::string source, std::string filename = "app.js");
  void reload_from_disk();
  void shutdown();

  // Access the underlying dual-thread Engine (e.g. for host modules to emit_host_event).
  [[nodiscard]] Engine* engine() const noexcept;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

struct LinuxAppOptions {
  std::string app_id = "dev.cppsh.host";
  std::string title = "cppsh";
  int width = 480;
  int height = 680;
  std::string module_source;
  std::string module_filename = "app.js";
  std::string watch_path;
  std::string storage_path;
  std::shared_ptr<const NativeRegistry> registry;
  std::unordered_map<std::string, NativeWidgetFactory> native_widgets;
  std::shared_ptr<const cppsh::Bundle> bundle;
  int exit_after_ms = 0;  // >0: auto-close window after N ms (useful for smoke testing)
  bool devtools_enabled = false;
};

// Runs a standalone GTK 4 application window backed by a CppshSurface.
int run_linux_app(const LinuxAppOptions& options);

}  // namespace cppsh::linux_platform
