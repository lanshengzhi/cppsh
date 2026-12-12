#pragma once

#include "cppsh/core/desktop.hpp"
#include "cppsh/core/extension.hpp"
#include "cppsh/core/ops.hpp"
#include "cppsh/core/reactive.hpp"
#include "cppsh/core/types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cppsh {

inline constexpr char kBytecodeMagic[4] = {'Q', 'J', 'S', 'B'};

struct JsEvalResult {
  bool ok = true;
  std::string error;
};

struct BytecodeResult {
  bool ok = true;
  std::vector<uint8_t> bytes;
  std::string error;
};

struct HttpRequest {
  std::string url;
  std::string method = "GET";
  std::unordered_map<std::string, std::string> headers;
  std::string body;
};

struct HttpResponse {
  bool ok = false;
  int status = 0;
  std::string status_text;
  std::unordered_map<std::string, std::string> headers;
  std::string body;
  std::string error;  // Non-empty on network/transport failure
};

struct StorageBackend {
  std::function<std::optional<std::string>(std::string_view key)> get;
  std::function<void(std::string_view key, std::string_view value)> set;
  std::function<void(std::string_view key)> remove;
  std::function<void()> clear;
  std::function<std::vector<std::string>()> keys;
};

// Host callbacks wired by Engine / HeadlessEngine into JsRuntime.
struct JsHostServices {
  std::function<void(uint32_t timer_id, uint64_t delay_ms, bool repeat)> schedule_timer;
  std::function<void(uint32_t timer_id)> cancel_timer;
  std::function<void(uint64_t promise_id, HttpRequest req)> start_fetch;
  std::function<void(uint64_t promise_id, std::string text)> clipboard_write;
  std::function<void(uint64_t promise_id)> clipboard_read;
  std::function<void(uint64_t promise_id, ClipboardImage image)> clipboard_write_image;
  std::function<void(uint64_t promise_id)> clipboard_read_image;
  std::function<void(uint64_t promise_id, OpenFileDialogOptions options)> open_file_dialog;
  std::function<void(uint64_t promise_id, OpenFolderDialogOptions options)> open_folder_dialog;
  std::function<void(uint64_t promise_id, SaveFileDialogOptions options)> save_file_dialog;
  std::function<void(uint64_t promise_id, std::string uri)> open_external;
  std::function<void(uint64_t promise_id, NotificationOptions options)> notify;
  std::function<void(uint64_t promise_id, WindowActionRequest req)> window_action;
  std::function<void(uint64_t promise_id, NativeAsyncResult result)> post_async_result;
  StorageBackend storage;
};

// QuickJS-ng host managing native modules (`cppsh`, `cppsh/desktop`, `cppsh:rt`,
// plus host-registered C++ modules in NativeRegistry), reactive graph, timers, fetch,
// Storage, Context, ErrorBoundary, env signals, templates, and bytecode loading.
class JsRuntime {
 public:
  explicit JsRuntime(std::shared_ptr<const NativeRegistry> registry = nullptr,
                     JsHostServices services = {});
  ~JsRuntime();

  JsRuntime(const JsRuntime&) = delete;
  JsRuntime& operator=(const JsRuntime&) = delete;

  void set_base_dir(std::string dir);
  void set_env(const EnvState& env);

  // Evaluates ES module JS source or precompiled QJSB bytecode (auto-detected).
  JsEvalResult eval_module(std::string_view source, std::string_view filename = "app.js");
  JsEvalResult eval_bytecode(std::span<const uint8_t> bytes);

  // Compiles an ES module to QuickJS bytecode prefixed with kBytecodeMagic ("QJSB").
  static BytecodeResult compile_bytecode(std::string_view source,
                                         std::string_view filename = "app.js",
                                         std::shared_ptr<const NativeRegistry> registry = nullptr);

  // Dispatch native events to JS handlers registered on node_id.
  JsEvalResult dispatch_press(NodeId node_id);
  JsEvalResult dispatch_change_text(NodeId node_id, std::string_view text);
  JsEvalResult dispatch_submit(NodeId node_id, std::string_view text);
  JsEvalResult dispatch_scroll(NodeId node_id, ScrollMetrics metrics);
  JsEvalResult dispatch_dismiss(NodeId node_id);
  JsEvalResult dispatch_close(NodeId node_id);
  JsEvalResult dispatch_native_event(NodeId node_id, const NativeValue& payload);
  JsEvalResult dispatch_key_down(NodeId node_id, const KeyEvent& key_event);
  JsEvalResult dispatch_hover_in(NodeId node_id);
  JsEvalResult dispatch_hover_out(NodeId node_id);
  JsEvalResult dispatch_focus(NodeId node_id);
  JsEvalResult dispatch_blur(NodeId node_id);
  JsEvalResult dispatch_pointer_down(NodeId node_id, const PointerEvent& event);
  JsEvalResult dispatch_pointer_move(NodeId node_id, const PointerEvent& event);
  JsEvalResult dispatch_pointer_up(NodeId node_id, const PointerEvent& event);
  JsEvalResult dispatch_context_menu(NodeId node_id, const ContextMenuEvent& event);
  JsEvalResult dispatch_file_drop(NodeId node_id, const FileDropEvent& event);

  [[nodiscard]] NodeId pointer_capture_target(int32_t pointer_id) const noexcept;

  // Async completions driven by Engine thread
  JsEvalResult fire_timer(uint32_t timer_id);
  JsEvalResult settle_promise(uint64_t promise_id, const NativeAsyncResult& result);
  JsEvalResult settle_desktop_promise(uint64_t promise_id, const DesktopAsyncResult& result);
  JsEvalResult settle_fetch(uint64_t promise_id, const HttpResponse& response);

  JsEvalResult drain_jobs();
  std::vector<Op> take_ops();

  using LogSink = std::function<void(std::string_view level, std::string_view message)>;
  void set_log_sink(LogSink sink);

  [[nodiscard]] uint32_t allocated_node_count() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cppsh
