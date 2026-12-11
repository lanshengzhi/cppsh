#pragma once

#include "cppsh/core/types.hpp"

#include <string>

namespace cppsh::linux_platform {

struct LinuxAppOptions {
  std::string app_id = "dev.cppsh.host";
  std::string title = "cppsh";
  int width = 480;
  int height = 680;
  std::string module_source;
  std::string module_filename = "app.js";
  // If non-empty, watches this file with GFileMonitor (inotify) and hot-reloads on change.
  std::string watch_path;
  int exit_after_ms = 0;  // >0: auto-close window after N ms (useful for smoke testing)
};

// Runs a GTK 4 application window backed by a dual-thread cppsh Engine.
int run_linux_app(const LinuxAppOptions& options);

}  // namespace cppsh::linux_platform
