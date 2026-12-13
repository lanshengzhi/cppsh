#pragma once

#include "cppsh/core/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace cppsh {

enum class MenuItemKind : uint8_t {
  Item = 0,
  Separator = 1,
  Submenu = 2,
};

struct MenuItem {
  std::string id;
  std::string label;
  std::string shortcut;
  MenuItemKind kind = MenuItemKind::Item;
  bool checked = false;
  bool enabled = true;
  std::vector<MenuItem> submenu;

  bool operator==(const MenuItem&) const = default;
};

struct PopupMenuOptions {
  NodeId anchor = kInvalidNodeId;
  std::optional<Bounds> anchor_rect;
  std::vector<MenuItem> items;
  PopoverPlacement placement = PopoverPlacement::BottomStart;
  Points offset = 4.0f;

  bool operator==(const PopupMenuOptions&) const = default;
};

enum class TitlebarStyle : uint8_t {
  Default = 0,
  Custom = 1,
  Hidden = 2,
};

enum class WindowAction : uint8_t {
  Maximize = 0,
  Unmaximize = 1,
  Minimize = 2,
  Fullscreen = 3,
  Unfullscreen = 4,
  RequestAttention = 5,
  Close = 6,
};

struct WindowActionRequest {
  NodeId node_id = kInvalidNodeId;
  std::string window_id;
  WindowAction action = WindowAction::RequestAttention;

  bool operator==(const WindowActionRequest&) const = default;
};

struct FileDropEvent {
  std::vector<std::string> paths;
  std::vector<std::string> uris;
  Points x = 0.0f;
  Points y = 0.0f;

  bool operator==(const FileDropEvent&) const = default;
};

struct FileDialogFilter {
  std::string name;
  std::vector<std::string> extensions;
  std::vector<std::string> mime_types;

  bool operator==(const FileDialogFilter&) const = default;
};

struct OpenFileDialogOptions {
  std::string title;
  std::string default_path;
  std::string accept_label;
  bool multiple = false;
  std::vector<FileDialogFilter> filters;

  bool operator==(const OpenFileDialogOptions&) const = default;
};

struct OpenFolderDialogOptions {
  std::string title;
  std::string default_path;
  std::string accept_label;
  bool multiple = false;

  bool operator==(const OpenFolderDialogOptions&) const = default;
};

struct SaveFileDialogOptions {
  std::string title;
  std::string default_path;
  std::string default_name;
  std::string accept_label;
  std::vector<FileDialogFilter> filters;

  bool operator==(const SaveFileDialogOptions&) const = default;
};

enum class NotificationPriority : uint8_t {
  Normal = 0,
  Low = 1,
  High = 2,
  Urgent = 3,
};

struct NotificationOptions {
  std::string id;
  std::string title;
  std::string body;
  std::string icon;
  NotificationPriority priority = NotificationPriority::Normal;

  bool operator==(const NotificationOptions&) const = default;
};

// Lightweight clipboard MIME/format availability probe (avoids decoding image payloads).
struct ClipboardFormats {
  bool has_text = false;
  bool has_image = false;

  constexpr bool operator==(const ClipboardFormats&) const = default;
};

struct ClipboardImage {
  std::vector<uint8_t> bytes;
  std::string mime_type = "image/png";
  int32_t width = 0;
  int32_t height = 0;

  bool operator==(const ClipboardImage&) const = default;
};

struct DesktopVoidResult {
  bool ok = true;
  std::string error;

  static DesktopVoidResult success() { return DesktopVoidResult{true, {}}; }
  static DesktopVoidResult fail(std::string err) { return DesktopVoidResult{false, std::move(err)}; }
};

struct DesktopStringResult {
  bool ok = true;
  std::string value;
  std::string error;

  static DesktopStringResult ok_value(std::string v) {
    return DesktopStringResult{true, std::move(v), {}};
  }
  static DesktopStringResult fail(std::string err) {
    return DesktopStringResult{false, {}, std::move(err)};
  }
};

struct DesktopPathsResult {
  bool ok = true;
  bool cancelled = false;
  std::vector<std::string> paths;
  std::string error;

  static DesktopPathsResult ok_paths(std::vector<std::string> p) {
    return DesktopPathsResult{true, false, std::move(p), {}};
  }
  static DesktopPathsResult cancel() { return DesktopPathsResult{true, true, {}, {}}; }
  static DesktopPathsResult fail(std::string err) {
    return DesktopPathsResult{false, false, {}, std::move(err)};
  }
};

struct DesktopPathResult {
  bool ok = true;
  bool cancelled = false;
  std::optional<std::string> path;
  std::string error;

  static DesktopPathResult ok_path(std::string p) {
    return DesktopPathResult{true, false, std::move(p), {}};
  }
  static DesktopPathResult cancel() { return DesktopPathResult{true, true, std::nullopt, {}}; }
  static DesktopPathResult fail(std::string err) {
    return DesktopPathResult{false, false, std::nullopt, std::move(err)};
  }
};

struct DesktopImageResult {
  bool ok = true;
  std::optional<ClipboardImage> image;
  std::string error;

  static DesktopImageResult ok_image(ClipboardImage img) {
    return DesktopImageResult{true, std::move(img), {}};
  }
  static DesktopImageResult empty() { return DesktopImageResult{true, std::nullopt, {}}; }
  static DesktopImageResult fail(std::string err) {
    return DesktopImageResult{false, std::nullopt, std::move(err)};
  }
};

using DesktopAsyncResult = std::variant<DesktopVoidResult,
                                        DesktopStringResult,
                                        DesktopPathsResult,
                                        DesktopPathResult,
                                        DesktopImageResult>;

}  // namespace cppsh
