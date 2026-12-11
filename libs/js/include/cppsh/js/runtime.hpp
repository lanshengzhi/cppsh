#pragma once

#include "cppsh/core/extension.hpp"
#include "cppsh/core/ops.hpp"
#include "cppsh/core/reactive.hpp"
#include "cppsh/core/types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cppsh {

struct JsEvalResult {
  bool ok = true;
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

// Host callbacks wired by Engine / HeadlessEngine into JsRuntime.
struct JsHostServices {
  std::function<void(uint32_t timer_id, uint64_t delay_ms, bool repeat)> schedule_timer;
  std::function<void(uint32_t timer_id)> cancel_timer;
  std::function<void(uint64_t promise_id, HttpRequest req)> start_fetch;
  std::function<void(uint64_t promise_id, std::string text)> clipboard_write;
  std::function<void(uint64_t promise_id)> clipboard_read;
  std::function<void(uint64_t promise_id, NativeAsyncResult result)> post_async_result;
};

// QuickJS-ng host managing native modules (`cppsh`, `cppsh/desktop`, `cppsh:rt`,
// plus host-registered C++ modules in NativeRegistry), reactive graph, timers, fetch, and DOM ops.
class JsRuntime {
 public:
  explicit JsRuntime(std::shared_ptr<const NativeRegistry> registry = nullptr,
                     JsHostServices services = {});
  ~JsRuntime();

  JsRuntime(const JsRuntime&) = delete;
  JsRuntime& operator=(const JsRuntime&) = delete;

  void set_base_dir(std::string dir);
  JsEvalResult eval_module(std::string_view source, std::string_view filename = "app.js");

  // Dispatch native events to JS handlers registered on node_id.
  JsEvalResult dispatch_press(NodeId node_id);
  JsEvalResult dispatch_change_text(NodeId node_id, std::string_view text);
  JsEvalResult dispatch_submit(NodeId node_id, std::string_view text);
  JsEvalResult dispatch_scroll(NodeId node_id, ScrollMetrics metrics);
  JsEvalResult dispatch_dismiss(NodeId node_id);
  JsEvalResult dispatch_close(NodeId node_id);
  JsEvalResult dispatch_native_event(NodeId node_id, const NativeValue& payload);
  JsEvalResult dispatch_key_down(NodeId node_id, const KeyEvent& key_event);

  // Async completions driven by Engine thread
  JsEvalResult fire_timer(uint32_t timer_id);
  JsEvalResult settle_promise(uint64_t promise_id, const NativeAsyncResult& result);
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
