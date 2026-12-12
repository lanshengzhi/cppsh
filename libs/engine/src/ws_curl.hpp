#pragma once

#include "cppsh/js/runtime.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <variant>

typedef void CURLM;

namespace cppsh::detail {

// Per-Engine background WebSocket I/O manager backed by libcurl (ws://, wss://, UDS).
// Spawns at most one lazily-started I/O thread per Engine instance; zero global mutable state.
class WsCurlManager {
 public:
  using EventCallback = std::function<void(uint64_t generation, WsEvent event)>;

  explicit WsCurlManager(EventCallback on_event);
  ~WsCurlManager();

  WsCurlManager(const WsCurlManager&) = delete;
  WsCurlManager& operator=(const WsCurlManager&) = delete;

  void connect(uint64_t generation, uint64_t ws_id, WsConnectRequest req);
  void send(uint64_t generation, uint64_t ws_id, WsFrame frame);
  void close(uint64_t generation, uint64_t ws_id, uint16_t code, std::string reason);
  void cancel_generation(uint64_t generation);
  void stop();

 private:
  struct CmdConnect {
    uint64_t generation = 0;
    uint64_t ws_id = 0;
    WsConnectRequest req;
  };
  struct CmdSend {
    uint64_t generation = 0;
    uint64_t ws_id = 0;
    WsFrame frame;
  };
  struct CmdClose {
    uint64_t generation = 0;
    uint64_t ws_id = 0;
    uint16_t code = 0;
    std::string reason;
  };
  struct CmdCancelGen {
    uint64_t generation = 0;
  };
  struct CmdStop {};

  using Cmd = std::variant<CmdConnect, CmdSend, CmdClose, CmdCancelGen, CmdStop>;

  void ensure_started_locked();
  void push_cmd(Cmd cmd, bool start_if_needed);
  void io_thread_main();

  EventCallback on_event_;
  std::mutex mu_;
  CURLM* multi_ = nullptr;
  std::deque<Cmd> cmds_;
  bool started_ = false;
  bool stopped_ = false;
  std::thread io_thread_;
};

}  // namespace cppsh::detail
