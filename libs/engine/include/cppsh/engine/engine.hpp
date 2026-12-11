#pragma once

#include "cppsh/core/core.hpp"
#include "cppsh/core/mount.hpp"
#include "cppsh/core/text.hpp"
#include "cppsh/js/runtime.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <variant>

namespace cppsh {

struct TurnResult {
  JsEvalResult js;
  MountBatch batch;
};

// Synchronous single-threaded engine for deterministic testing and tracing.
class HeadlessEngine {
 public:
  explicit HeadlessEngine(std::shared_ptr<TextEngine> text_engine = nullptr,
                          Size initial_viewport = Size{480.0f, 640.0f});

  TurnResult load_module(std::string_view source, std::string_view filename = "app.js");
  // Hot-reloads the app atomically; on JS error, keeps the existing UI intact.
  TurnResult reload_module(std::string_view source, std::string_view filename = "app.js");

  TurnResult dispatch_press(NodeId node_id);
  TurnResult dispatch_change_text(NodeId node_id, std::string_view text);
  TurnResult dispatch_submit(NodeId node_id, std::string_view text);
  TurnResult dispatch_scroll(NodeId node_id, Point offset);
  MountBatch resize(Size size);

  [[nodiscard]] Core& core() noexcept { return core_; }
  [[nodiscard]] const Core& core() const noexcept { return core_; }
  [[nodiscard]] JsRuntime& js() noexcept { return *js_; }

 private:
  Core core_;
  std::unique_ptr<JsRuntime> js_;
};

// Asynchronous dual-thread engine: owns QuickJS + Core + TextEngine on a dedicated thread
// and delivers immutable MountBatches to the platform main thread.
class Engine {
 public:
  using TextEngineFactory = std::function<std::shared_ptr<TextEngine>()>;
  using MountSink = std::function<void(MountBatch)>;
  using ErrorSink = std::function<void(std::string)>;
  using ErrorClearSink = std::function<void()>;

  struct Config {
    Size initial_viewport{480.0f, 640.0f};
    TextEngineFactory text_engine_factory;
    MountSink on_mount;
    ErrorSink on_error;
    ErrorClearSink on_error_clear;
  };

  explicit Engine(Config config);
  ~Engine();

  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  void load_module(std::string source, std::string filename = "app.js");
  void reload_module(std::string source, std::string filename = "app.js");
  void dispatch_press(NodeId node_id);
  void dispatch_change_text(NodeId node_id, std::string text);
  void dispatch_submit(NodeId node_id, std::string text);
  void dispatch_scroll(NodeId node_id, Point offset);
  void resize(Size size);
  void stop();

 private:
  struct CmdLoad {
    std::string source;
    std::string filename;
    bool is_reload = false;
  };
  struct CmdPress {
    NodeId node_id = kInvalidNodeId;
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
    Point offset;
  };
  struct CmdResize {
    Size size;
  };
  struct CmdStop {};

  using Command =
      std::variant<CmdLoad, CmdPress, CmdChangeText, CmdSubmit, CmdScroll, CmdResize, CmdStop>;

  void thread_main();
  void enqueue(Command cmd);

  Config config_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Command> queue_;
  bool stopped_ = false;
  std::thread worker_;
};

}  // namespace cppsh
