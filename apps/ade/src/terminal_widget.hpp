#pragma once

#include "cppsh/platform/linux/linux_app.hpp"
#include "terminal_session.hpp"

#include <memory>

namespace cppsh::ade {

/// Creates a NativeWidgetFactory for `<Native component="terminal" />` backed by
/// TerminalManager + libvterm + POSIX PTY + GTK4 Cairo/Pango rendering.
[[nodiscard]] cppsh::linux_platform::NativeWidgetFactory create_terminal_widget_factory(
    std::shared_ptr<TerminalManager> manager);

}  // namespace cppsh::ade
