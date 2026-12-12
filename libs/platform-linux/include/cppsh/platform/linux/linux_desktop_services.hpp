#pragma once

#include "cppsh/core/desktop.hpp"
#include "cppsh/core/ops.hpp"
#include "cppsh/engine/desktop_services.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <string_view>

namespace cppsh::linux_platform {

// Per-Surface host callbacks invoked exclusively on the GTK main thread.
struct LinuxDesktopHost {
  std::function<bool()> is_alive;
  std::function<GtkWindow*(const WindowActionRequest&)> resolve_window;
  std::function<GtkApplication*()> get_application;
};

// Constructs a per-Engine DesktopServices implementation backed by GTK 4 / GDK 4 / GIO
// (GtkFileDialog, GtkUriLauncher, GNotification, GdkClipboard textures, GtkWindow controls).
// Contains zero global mutable state.
DesktopServices make_linux_desktop_services(LinuxDesktopHost host);

// Applies declarative WindowProps (title, decorated, resizable, maximized, fullscreen, CSD)
// safely to a GtkWindow without triggering GTK criticals on already-realized windows.
void apply_gtk_window_props(GtkWindow* win, const WindowProps& wp);

// Parses an RFC 2483 text/uri-list string payload into a FileDropEvent.
FileDropEvent parse_uri_list_drop(std::string_view uri_list, Points x, Points y);

}  // namespace cppsh::linux_platform
