#pragma once

#include "cppsh/core/ops.hpp"
#include "cppsh/core/reactive.hpp"
#include "cppsh/core/types.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cppsh {

struct JsEvalResult {
  bool ok = true;
  std::string error;
};

// QuickJS-ng host managing native modules (`cppsh`, `cppsh/desktop`, `cppsh:rt`),
// native reactive graph bindings, and DOM-to-Op translation.
class JsRuntime {
 public:
  JsRuntime();
  ~JsRuntime();

  JsRuntime(const JsRuntime&) = delete;
  JsRuntime& operator=(const JsRuntime&) = delete;

  // Set base directory used to resolve relative asset paths (e.g. <Image source="./icon.png" />).
  void set_base_dir(std::string dir);

  // Evaluate an ES module source (e.g. compiled App.tsx bundle).
  JsEvalResult eval_module(std::string_view source, std::string_view filename = "app.js");

  // Dispatch native events to JS handlers registered on node_id.
  JsEvalResult dispatch_press(NodeId node_id);
  JsEvalResult dispatch_change_text(NodeId node_id, std::string_view text);
  JsEvalResult dispatch_submit(NodeId node_id, std::string_view text);
  JsEvalResult dispatch_scroll(NodeId node_id, Point offset);

  // Execute any pending JS microtasks (Promises).
  JsEvalResult drain_jobs();

  // Take all ops accumulated during the last JS turn.
  std::vector<Op> take_ops();

  // Optional log sink for console.log/warn/error
  using LogSink = std::function<void(std::string_view level, std::string_view message)>;
  void set_log_sink(LogSink sink);

  // Diagnostic: number of currently allocated nodes
  [[nodiscard]] uint32_t allocated_node_count() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cppsh
