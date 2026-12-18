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
  bool default_prevented = false;
};

struct BytecodeResult {
  bool ok = true;
  std::vector<uint8_t> bytes;
  std::string error;
};

struct TestRunSummary {
  int passed = 0;
  int failed = 0;
  std::string json;
};

struct HttpRequest {
  std::string url;
  std::string method = "GET";
  std::unordered_map<std::string, std::string> headers;
  std::string body;
};

struct HttpResponseHead {
  bool ok = false;
  int status = 0;
  std::string status_text;
  std::unordered_map<std::string, std::string> headers;
};

struct HttpResponse {
  bool ok = false;
  int status = 0;
  std::string status_text;
  std::unordered_map<std::string, std::string> headers;
  std::string body;
  std::string error;  // Non-empty on network/transport failure
};

struct WsConnectRequest {
  std::string url;
  std::string unix_socket_path;
  std::vector<std::string> protocols;
  std::unordered_map<std::string, std::string> headers;
};

struct WsFrame {
  bool is_binary = false;
  std::vector<uint8_t> data;
};

struct WsEvent {
  enum class Kind : uint8_t { Open, Message, Error, Close };
  Kind kind = Kind::Open;
  uint64_t ws_id = 0;
  bool is_binary = false;
  std::vector<uint8_t> payload;
  uint16_t close_code = 1005;
  std::string close_reason;
  bool was_clean = false;
  std::string protocol;
  std::string error;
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
  std::function<void(uint64_t fetch_id)> cancel_fetch;
  std::function<void(uint64_t promise_id, std::string text)> clipboard_write;
  std::function<void(uint64_t promise_id)> clipboard_read;
  std::function<std::string()> get_selected_text;
  std::function<void()> clear_selection;
  std::function<void(uint64_t promise_id, ClipboardImage image)> clipboard_write_image;
  std::function<void(uint64_t promise_id)> clipboard_read_image;
  std::function<void(uint64_t promise_id, OpenFileDialogOptions options)> open_file_dialog;
  std::function<void(uint64_t promise_id, OpenFolderDialogOptions options)> open_folder_dialog;
  std::function<void(uint64_t promise_id, SaveFileDialogOptions options)> save_file_dialog;
  std::function<void(uint64_t promise_id, std::string uri)> open_external;
  std::function<void(uint64_t promise_id, NotificationOptions options)> notify;
  std::function<void(uint64_t promise_id, WindowActionRequest req)> window_action;
  std::function<void(uint64_t promise_id, NativeAsyncResult result)> post_async_result;
  std::function<void(uint64_t ws_id, WsConnectRequest req)> ws_connect;
  std::function<void(uint64_t ws_id, WsFrame frame)> ws_send;
  std::function<void(uint64_t ws_id, uint16_t code, std::string reason)> ws_close;
  std::function<std::optional<Bounds>(NodeId id, const InputProps* latest_props)> query_caret_rect;
  std::function<std::optional<std::pair<uint32_t, uint32_t>>(NodeId id)> query_input_selection;
  std::function<bool(NodeId id,
                     uint32_t start_utf16,
                     uint32_t end_utf16,
                     const InputProps* latest_props)>
      set_input_selection;
  std::function<std::optional<std::string>(NodeId id,
                                           std::string_view text,
                                           std::optional<uint32_t> replace_start_utf16,
                                           std::optional<uint32_t> replace_end_utf16,
                                           const InputProps* latest_props)>
      insert_input_text;
  std::function<std::optional<NodeMeasure>(NodeId id)> query_node_measure;
  std::function<std::optional<ScrollMetrics>(NodeId id)> query_scroll_metrics;
  std::function<bool(NodeId id)> query_scroll_horizontal;
  StorageBackend storage;

  // Optional synchronous hooks used by the headless Test Driver (`cppsh/testing`).
  std::function<void()> flush_sync;
  std::function<NativeValue(const NativeValue&)> test_action;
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
  void set_test_mode(bool enabled);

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
  JsEvalResult dispatch_paste(NodeId node_id, const PasteEvent& event);
  JsEvalResult dispatch_window_bounds_change(NodeId node_id, const WindowBounds& bounds);
  JsEvalResult dispatch_host_event(std::string_view module,
                                   std::string_view event,
                                   const NativeValue& payload);
  JsEvalResult dispatch_key_down(NodeId node_id,
                                 const KeyEvent& key_event,
                                 bool apply_input_default = true);
  JsEvalResult dispatch_key_up(NodeId node_id, const KeyEvent& key_event);
  JsEvalResult dispatch_hover_in(NodeId node_id);
  JsEvalResult dispatch_hover_out(NodeId node_id);
  JsEvalResult dispatch_focus(NodeId node_id);
  JsEvalResult dispatch_blur(NodeId node_id);
  JsEvalResult blur_focused();
  JsEvalResult dispatch_pointer_down(NodeId node_id, const PointerEvent& event);
  JsEvalResult dispatch_pointer_move(NodeId node_id, const PointerEvent& event);
  JsEvalResult dispatch_pointer_up(NodeId node_id, const PointerEvent& event);
  JsEvalResult dispatch_context_menu(NodeId node_id, const ContextMenuEvent& event);
  JsEvalResult dispatch_file_drop(NodeId node_id, const FileDropEvent& event);
  JsEvalResult dispatch_menu_select(uint64_t menu_id, std::string_view item_id);
  JsEvalResult dispatch_menu_close(uint64_t menu_id);
  JsEvalResult dispatch_selection_change(const SelectionChangeEvent& event);
  JsEvalResult dispatch_input_selection_change(const InputSelectionChangeEvent& event);

  [[nodiscard]] NodeId pointer_capture_target(int32_t pointer_id) const noexcept;

  // Async completions driven by Engine thread
  JsEvalResult fire_timer(uint32_t timer_id);
  JsEvalResult settle_promise(uint64_t promise_id, const NativeAsyncResult& result);
  JsEvalResult settle_desktop_promise(uint64_t promise_id, const DesktopAsyncResult& result);
  JsEvalResult settle_fetch(uint64_t promise_id, const HttpResponse& response);
  JsEvalResult fetch_headers(uint64_t fetch_id, const HttpResponseHead& head);
  JsEvalResult fetch_chunk(uint64_t fetch_id, std::span<const uint8_t> chunk);
  JsEvalResult fetch_end(uint64_t fetch_id, std::string_view error = {});
  JsEvalResult dispatch_ws_event(const WsEvent& event);

  JsEvalResult drain_jobs();
  std::vector<Op> take_ops();

  // Dynamic-height <List> layout-height feedback (zero-cost O(1) guard when none exist).
  [[nodiscard]] bool has_dynamic_lists() const noexcept;
  bool sync_list_layouts(const std::function<std::optional<Bounds>(NodeId)>& get_frame);

  using LogSink = std::function<void(std::string_view level, std::string_view message)>;
  void set_log_sink(LogSink sink);

  [[nodiscard]] uint32_t allocated_node_count() const noexcept;
  [[nodiscard]] size_t active_host_subscription_count() const noexcept;
  [[nodiscard]] NodeId focused_node() const noexcept;
  void sync_input_value(NodeId id, std::string_view value);

  // ---- Headless Test Driver inspection & runner ----
  [[nodiscard]] NodeId find_by_test_id(std::string_view test_id) const noexcept;
  [[nodiscard]] NodeId resolve_press_target(NodeId id) const noexcept;
  [[nodiscard]] std::vector<NodeId> child_nodes(NodeId parent) const;
  [[nodiscard]] Tag node_tag(NodeId id) const noexcept;
  [[nodiscard]] std::optional<std::string> node_test_id(NodeId id) const;
  [[nodiscard]] std::optional<std::string> node_placeholder(NodeId id) const;
  [[nodiscard]] bool has_test_http_handler() const noexcept;
  [[nodiscard]] bool has_test_ws_handler() const noexcept;
  void call_test_http_handler(uint64_t promise_id, const HttpRequest& req);
  void call_test_ws_handler(std::string_view method, uint64_t ws_id, const NativeValue& payload);
  TestRunSummary run_tests();

  // Opaque internal implementation (defined in runtime_impl.hpp; never exposed to C++ API callers).
  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

}  // namespace cppsh
