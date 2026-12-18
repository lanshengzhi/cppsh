#pragma once

#include <gtk/gtk.h>

#include <memory>

#include "cppsh/engine/inspector.hpp"

namespace cppsh {
class Engine;
}

namespace cppsh::linux_platform {

// Interactive element inspector overlay hosted inside a CppshSurface's GtkOverlay.
// Only active while opened; when closed it removes its event controllers and queues no snapshots.
class DevToolsOverlay {
 public:
  DevToolsOverlay(GtkWidget* parent_overlay, GtkWidget* root_view, Engine* engine);
  ~DevToolsOverlay();

  DevToolsOverlay(const DevToolsOverlay&) = delete;
  DevToolsOverlay& operator=(const DevToolsOverlay&) = delete;

  void set_open(bool open);
  [[nodiscard]] bool is_open() const noexcept;
  void set_picking(bool picking);
  [[nodiscard]] bool is_picking() const noexcept;

  // Must be called on the GTK main thread.
  void update_snapshot(std::shared_ptr<const InspectionSnapshot> snapshot);
  void shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cppsh::linux_platform
