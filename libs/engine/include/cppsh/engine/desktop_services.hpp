#pragma once

#include "cppsh/core/desktop.hpp"

#include <functional>
#include <string>

namespace cppsh {

// Injectable per-Engine OS desktop integration seam.
// Zero global mutable state: every HeadlessEngine / Engine / CppshSurface receives its own instance.
struct DesktopServices {
  std::function<void(std::string text, std::function<void(DesktopVoidResult)> done)>
      clipboard_write_text;
  std::function<void(std::function<void(DesktopStringResult)> done)> clipboard_read_text;
  std::function<void(ClipboardImage image, std::function<void(DesktopVoidResult)> done)>
      clipboard_write_image;
  std::function<void(std::function<void(DesktopImageResult)> done)> clipboard_read_image;
  // Optional lightweight clipboard format probe (checks text/image availability without decoding).
  std::function<void(std::function<void(ClipboardFormats)> done)> clipboard_probe;

  std::function<void(OpenFileDialogOptions options, std::function<void(DesktopPathsResult)> done)>
      open_file_dialog;
  std::function<void(OpenFolderDialogOptions options, std::function<void(DesktopPathsResult)> done)>
      open_folder_dialog;
  std::function<void(SaveFileDialogOptions options, std::function<void(DesktopPathResult)> done)>
      save_file_dialog;

  std::function<void(std::string uri, std::function<void(DesktopVoidResult)> done)> open_external;
  std::function<void(NotificationOptions options, std::function<void(DesktopVoidResult)> done)>
      notify;
  std::function<void(WindowActionRequest req, std::function<void(DesktopVoidResult)> done)>
      window_action;
};

}  // namespace cppsh
