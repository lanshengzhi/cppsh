#pragma once

#include "cppsh/core/core.hpp"
#include "cppsh/core/extension.hpp"
#include "cppsh/core/mount.hpp"
#include "cppsh/core/text.hpp"
#include "cppsh/engine/desktop_services.hpp"
#include "cppsh/engine/inspector.hpp"
#include "cppsh/js/runtime.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>

namespace cppsh {

struct TurnResult {
  JsEvalResult js;
  MountBatch batch;
  bool default_prevented = false;
};

using HttpTransport = std::function<HttpResponse(const HttpRequest&)>;

struct WsTransport {
  std::function<void(uint64_t ws_id, WsConnectRequest req)> connect;
  std::function<void(uint64_t ws_id, WsFrame frame)> send;
  std::function<void(uint64_t ws_id, uint16_t code, std::string reason)> close;
};

struct ClipboardBackend {
  std::function<void(std::string text, std::function<void(NativeAsyncResult)> done)> write_text;
  std::function<void(std::function<void(NativeAsyncResult)> done)> read_text;
};

// Synchronous single-threaded engine for deterministic testing and tracing.
class HeadlessEngine {
 public:
  struct Options {
    std::shared_ptr<TextEngine> text_engine;
    std::shared_ptr<const NativeRegistry> registry;
    Size initial_viewport{480.0f, 640.0f};
    HttpTransport http_transport;
    WsTransport ws_transport;
    DesktopServices desktop_services;
  };

  explicit HeadlessEngine(std::shared_ptr<TextEngine> text_engine = nullptr,
                          Size initial_viewport = Size{480.0f, 640.0f});
  explicit HeadlessEngine(Options options);
  ~HeadlessEngine();

  HeadlessEngine(const HeadlessEngine&) = delete;
  HeadlessEngine& operator=(const HeadlessEngine&) = delete;

  TurnResult load_module(std::string_view source, std::string_view filename = "app.js");
  TurnResult reload_module(std::string_view source, std::string_view filename = "app.js");

  TurnResult dispatch_press(NodeId node_id);
  TurnResult dispatch_span_press(NodeId text_node, Points x, Points y);
  TurnResult dispatch_span_hover(NodeId text_node, Points x, Points y, bool inside);
  TurnResult dispatch_change_text(NodeId node_id, std::string_view text);
  TurnResult dispatch_submit(NodeId node_id, std::string_view text);
  TurnResult dispatch_scroll(NodeId node_id, ScrollMetrics metrics);
  TurnResult dispatch_dismiss(NodeId node_id);
  TurnResult dispatch_close(NodeId node_id);
  TurnResult dispatch_native_event(NodeId node_id, const NativeValue& payload);
  TurnResult dispatch_key_down(NodeId node_id, const KeyEvent& key_event);
  TurnResult dispatch_key_down(const KeyEvent& key_event) {
    return dispatch_key_down(kInvalidNodeId, key_event);
  }
  TurnResult dispatch_key_up(NodeId node_id, const KeyEvent& key_event);
  TurnResult dispatch_key_up(const KeyEvent& key_event) {
    return dispatch_key_up(kInvalidNodeId, key_event);
  }
  TurnResult dispatch_hover_in(NodeId node_id);
  TurnResult dispatch_hover_out(NodeId node_id);
  TurnResult dispatch_native_hover(NodeId node_id, bool hovered);
  TurnResult dispatch_native_active(NodeId node_id, bool pressed);
  TurnResult dispatch_focus(NodeId node_id);
  TurnResult dispatch_blur(NodeId node_id);
  TurnResult dispatch_pointer_down(NodeId node_id, const PointerEvent& event, int click_count = 1);
  TurnResult dispatch_pointer_move(NodeId node_id, const PointerEvent& event);
  TurnResult dispatch_pointer_up(NodeId node_id, const PointerEvent& event);
  TurnResult dispatch_context_menu(NodeId node_id, const ContextMenuEvent& event);
  TurnResult dispatch_input_scroll(NodeId node_id, Points dx, Points dy);
  TurnResult dispatch_ime_preedit(NodeId node_id, std::string_view preedit, uint32_t cursor_bytes);
  TurnResult dispatch_ime_commit(NodeId node_id, std::string_view text);
  TurnResult dispatch_file_drop(NodeId node_id, const FileDropEvent& event);
  TurnResult dispatch_window_bounds_change(NodeId window_id, const WindowBounds& bounds);
  TurnResult dispatch_menu_select(uint64_t menu_id, std::string_view item_id);
  TurnResult dispatch_menu_close(uint64_t menu_id);
  TurnResult emit_host_event(std::string module, std::string event, NativeValue payload);
  MountBatch clear_selection();

  MountBatch resize(Size size);
  MountBatch resize_window(NodeId window_id, Size size);
  TurnResult set_color_scheme(ColorScheme scheme);
  TurnResult set_scale_factor(float scale);

  // Advances virtual clock by `ms` milliseconds and fires all due timers in order.
  TurnResult advance_time(uint64_t ms);
  TurnResult dispatch_ws_event(const WsEvent& event);

  [[nodiscard]] Core& core() noexcept { return core_; }
  [[nodiscard]] const Core& core() const noexcept { return core_; }
  [[nodiscard]] JsRuntime& js() noexcept { return *js_; }
  [[nodiscard]] const std::string& clipboard_text() const noexcept { return clipboard_text_; }
  void set_clipboard_text(std::string text) { clipboard_text_ = std::move(text); }
  [[nodiscard]] const std::optional<ClipboardImage>& clipboard_image() const noexcept {
    return clipboard_image_;
  }
  [[nodiscard]] NodeId focused_node() const noexcept {
    return js_ ? js_->focused_node() : kInvalidNodeId;
  }
  [[nodiscard]] std::shared_ptr<const InspectionSnapshot> inspect_tree() const {
    return js_ ? build_inspection_snapshot(core_, *js_) : nullptr;
  }

  // ---- Test Driver support ----
  void set_base_dir(std::string dir) {
    if (js_) js_->set_base_dir(std::move(dir));
  }
  TestRunSummary run_tests() {
    return js_ ? js_->run_tests() : TestRunSummary{};
  }

 private:
  struct ScheduledTimer {
    uint32_t id = 0;
    uint64_t due_ms = 0;
    uint64_t interval_ms = 0;
    bool repeat = false;
  };

  JsHostServices make_services();

  Core core_;
  std::shared_ptr<const NativeRegistry> registry_;
  HttpTransport http_transport_;
  WsTransport ws_transport_;
  DesktopServices desktop_services_;
  EnvState env_{};
  std::string clipboard_text_;
  std::optional<ClipboardImage> clipboard_image_;
  std::unordered_map<std::string, std::string> storage_;
  uint64_t now_ms_ = 0;
  std::vector<ScheduledTimer> timers_;
  std::unique_ptr<JsRuntime> js_;

  // Background host async_fn callbacks are queued here and settled on the Engine thread.
  // Held via shared_ptr so callbacks from outliving worker threads safely drop results.
  struct AsyncResultQueue {
    std::thread::id engine_thread_id = std::this_thread::get_id();
    std::mutex mu;
    std::vector<std::pair<uint64_t, NativeAsyncResult>> pending;
    bool alive = true;  // guarded by mu
  };
  std::shared_ptr<AsyncResultQueue> async_queue_ = std::make_shared<AsyncResultQueue>();
  Size initial_viewport_{};
  void drain_async_completions();
  NativeValue handle_test_action(const NativeValue& req);
};

// Asynchronous dual-thread engine: owns QuickJS + Core + TextEngine + Timer scheduler
// + bounded cancellable HTTP worker pool on a dedicated thread.
class Engine {
 public:
  using TextEngineFactory = std::function<std::shared_ptr<TextEngine>()>;
  using MountSink = std::function<void(MountBatch)>;
  using ErrorSink = std::function<void(std::string)>;
  using ErrorClearSink = std::function<void()>;
  using SnapshotSink = std::function<void(std::shared_ptr<const InspectionSnapshot>)>;

  struct Config {
    Size initial_viewport{480.0f, 640.0f};
    ColorScheme initial_color_scheme = ColorScheme::Light;
    float initial_scale_factor = 1.0f;
    TextEngineFactory text_engine_factory;
    std::shared_ptr<const NativeRegistry> registry;
    HttpTransport http_transport;
    ClipboardBackend clipboard;
    DesktopServices desktop_services;
    std::string storage_path;  // Optional persistent KV storage file path (empty = isolated in-memory)
    MountSink on_mount;
    ErrorSink on_error;
    ErrorClearSink on_error_clear;
    SnapshotSink on_snapshot;
  };

  explicit Engine(Config config);
  ~Engine();

  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  void load_module(std::string source, std::string filename = "app.js");
  void reload_module(std::string source, std::string filename = "app.js");
  void dispatch_press(NodeId node_id);
  void dispatch_span_press(NodeId text_node, Points x, Points y);
  void dispatch_span_hover(NodeId text_node, Points x, Points y, bool inside);
  void dispatch_change_text(NodeId node_id, std::string text);
  void dispatch_submit(NodeId node_id, std::string text);
  void dispatch_scroll(NodeId node_id, ScrollMetrics metrics);
  void dispatch_dismiss(NodeId node_id);
  void dispatch_close(NodeId node_id);
  void dispatch_native_event(NodeId node_id, NativeValue payload);
  void dispatch_key_down(NodeId node_id, KeyEvent key_event);
  void dispatch_key_down(KeyEvent key_event) {
    dispatch_key_down(kInvalidNodeId, std::move(key_event));
  }
  void dispatch_key_up(NodeId node_id, KeyEvent key_event);
  void dispatch_key_up(KeyEvent key_event) {
    dispatch_key_up(kInvalidNodeId, std::move(key_event));
  }
  void dispatch_hover_in(NodeId node_id);
  void dispatch_hover_out(NodeId node_id);
  void dispatch_native_hover(NodeId node_id, bool hovered);
  void dispatch_native_active(NodeId node_id, bool pressed);
  void dispatch_focus(NodeId node_id);
  void dispatch_blur(NodeId node_id);
  void dispatch_pointer_down(NodeId node_id, PointerEvent event, int click_count = 1);
  void dispatch_pointer_move(NodeId node_id, PointerEvent event);
  void dispatch_pointer_up(NodeId node_id, PointerEvent event);
  void dispatch_context_menu(NodeId node_id, ContextMenuEvent event);
  void dispatch_input_scroll(NodeId node_id, Points dx, Points dy);
  void dispatch_ime_preedit(NodeId node_id, std::string preedit, uint32_t cursor_bytes);
  void dispatch_ime_commit(NodeId node_id, std::string text);
  void dispatch_file_drop(NodeId node_id, FileDropEvent event);
  void dispatch_window_bounds_change(NodeId window_id, WindowBounds bounds);
  void dispatch_menu_select(uint64_t menu_id, std::string item_id);
  void dispatch_menu_close(uint64_t menu_id);
  // Thread-safe host -> JS event push (safe to call from any background IO thread).
  void emit_host_event(std::string module, std::string event, NativeValue payload);
  void clear_selection();
  void resize(Size size);
  void resize_window(NodeId window_id, Size size);
  void set_color_scheme(ColorScheme scheme);
  void set_scale_factor(float scale);
  // Enables/disables continuous InspectionSnapshot pushes after each commit (DevTools).
  void set_devtools_enabled(bool enabled);
  // One-shot tree snapshot request (e.g. --dump-tree), invoked on the Engine thread.
  void request_snapshot(SnapshotSink callback);
  void stop();

 private:
  using Clock = std::chrono::steady_clock;

  struct LiveTimer {
    uint32_t id = 0;
    uint64_t generation = 0;
    Clock::time_point due;
    std::chrono::milliseconds interval{0};
    bool repeat = false;
  };

  struct CmdLoad {
    std::string source;
    std::string filename;
    bool is_reload = false;
  };
  struct CmdPress {
    NodeId node_id = kInvalidNodeId;
  };
  struct CmdSpanPress {
    NodeId text_node = kInvalidNodeId;
    Points x = 0.0f;
    Points y = 0.0f;
  };
  struct CmdSpanHover {
    NodeId text_node = kInvalidNodeId;
    Points x = 0.0f;
    Points y = 0.0f;
    bool inside = false;
  };
  struct CmdChangeText {
    NodeId node_id = kInvalidNodeId;
    std::string text;
  };
  struct CmdSubmit {
    NodeId node_id = kInvalidNodeId;
    std::string text;
  };
  struct CmdScroll {
    NodeId node_id = kInvalidNodeId;
    ScrollMetrics metrics;
  };
  struct CmdDismiss {
    NodeId node_id = kInvalidNodeId;
  };
  struct CmdClose {
    NodeId node_id = kInvalidNodeId;
  };
  struct CmdNativeEvent {
    NodeId node_id = kInvalidNodeId;
    NativeValue payload;
  };
  struct CmdKeyDown {
    NodeId node_id = kInvalidNodeId;
    KeyEvent key_event;
  };
  struct CmdKeyUp {
    NodeId node_id = kInvalidNodeId;
    KeyEvent key_event;
  };
  struct CmdHoverIn {
    NodeId node_id = kInvalidNodeId;
  };
  struct CmdHoverOut {
    NodeId node_id = kInvalidNodeId;
  };
  struct CmdNativeHover {
    NodeId node_id = kInvalidNodeId;
    bool hovered = false;
  };
  struct CmdNativeActive {
    NodeId node_id = kInvalidNodeId;
    bool pressed = false;
  };
  struct CmdFocus {
    NodeId node_id = kInvalidNodeId;
  };
  struct CmdBlur {
    NodeId node_id = kInvalidNodeId;
  };
  struct CmdPointerDown {
    NodeId node_id = kInvalidNodeId;
    PointerEvent event;
    int click_count = 1;
  };
  struct CmdPointerMove {
    NodeId node_id = kInvalidNodeId;
    PointerEvent event;
  };
  struct CmdPointerUp {
    NodeId node_id = kInvalidNodeId;
    PointerEvent event;
  };
  struct CmdContextMenu {
    NodeId node_id = kInvalidNodeId;
    ContextMenuEvent event;
  };
  struct CmdInputScroll {
    NodeId node_id = kInvalidNodeId;
    Points dx = 0.0f;
    Points dy = 0.0f;
  };
  struct CmdImePreedit {
    NodeId node_id = kInvalidNodeId;
    std::string preedit;
    uint32_t cursor_bytes = 0;
  };
  struct CmdImeCommit {
    NodeId node_id = kInvalidNodeId;
    std::string text;
  };
  struct CmdInputPaste {
    uint64_t generation = 0;
    NodeId node_id = kInvalidNodeId;
    std::string text;
    bool has_text = true;
    bool has_image = false;
  };
  struct CmdFileDrop {
    NodeId node_id = kInvalidNodeId;
    FileDropEvent event;
  };
  struct CmdWindowBounds {
    NodeId window_id = kInvalidNodeId;
    WindowBounds bounds;
  };
  struct CmdHostEvent {
    std::string module;
    std::string event;
    NativeValue payload;
  };
  struct CmdMenuSelect {
    uint64_t menu_id = 0;
    std::string item_id;
  };
  struct CmdMenuClose {
    uint64_t menu_id = 0;
  };
  struct CmdClearSelection {};
  struct CmdResize {
    NodeId window_id = kRootNodeId;
    Size size;
  };
  struct CmdColorScheme {
    ColorScheme scheme = ColorScheme::Light;
  };
  struct CmdScaleFactor {
    float scale = 1.0f;
  };
  struct CmdSettlePromise {
    uint64_t generation = 0;
    uint64_t promise_id = 0;
    NativeAsyncResult result;
  };
  struct CmdSettleDesktopPromise {
    uint64_t generation = 0;
    uint64_t promise_id = 0;
    DesktopAsyncResult result;
  };
  struct CmdSettleFetch {
    uint64_t generation = 0;
    uint64_t promise_id = 0;
    HttpResponse response;
  };
  struct CmdFetchHeaders {
    uint64_t generation = 0;
    uint64_t fetch_id = 0;
    HttpResponseHead head;
  };
  struct CmdFetchChunk {
    uint64_t generation = 0;
    uint64_t fetch_id = 0;
    std::vector<uint8_t> chunk;
  };
  struct CmdFetchEnd {
    uint64_t generation = 0;
    uint64_t fetch_id = 0;
    std::string error;
  };
  struct CmdWsEvent {
    uint64_t generation = 0;
    WsEvent event;
  };
  struct CmdDevtools {
    bool enabled = false;
  };
  struct CmdInspect {
    SnapshotSink callback;
  };
  struct CmdStop {};

  using Command = std::variant<CmdLoad,
                               CmdPress,
                               CmdSpanPress,
                               CmdSpanHover,
                               CmdChangeText,
                               CmdSubmit,
                               CmdScroll,
                               CmdDismiss,
                               CmdClose,
                               CmdNativeEvent,
                               CmdKeyDown,
                               CmdKeyUp,
                               CmdHoverIn,
                               CmdHoverOut,
                               CmdNativeHover,
                               CmdNativeActive,
                               CmdFocus,
                               CmdBlur,
                               CmdPointerDown,
                               CmdPointerMove,
                               CmdPointerUp,
                               CmdContextMenu,
                               CmdInputScroll,
                               CmdImePreedit,
                               CmdImeCommit,
                               CmdInputPaste,
                               CmdFileDrop,
                               CmdWindowBounds,
                               CmdHostEvent,
                               CmdMenuSelect,
                               CmdMenuClose,
                               CmdClearSelection,
                               CmdResize,
                               CmdColorScheme,
                               CmdScaleFactor,
                               CmdSettlePromise,
                               CmdSettleDesktopPromise,
                               CmdSettleFetch,
                               CmdFetchHeaders,
                               CmdFetchChunk,
                               CmdFetchEnd,
                               CmdWsEvent,
                               CmdDevtools,
                               CmdInspect,
                               CmdStop>;

  struct SharedInbox {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Command> queue;
    bool stopped = false;

    void push(Command cmd) {
      {
        std::lock_guard lock(mu);
        if (stopped) return;
        queue.push_back(std::move(cmd));
      }
      cv.notify_one();
    }
  };

  void thread_main();

  Config config_;
  std::shared_ptr<SharedInbox> inbox_;
  std::thread worker_;
};

}  // namespace cppsh
