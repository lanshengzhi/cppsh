#include "ws_curl.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cppsh::detail {

namespace {

void ensure_curl_global_init_ws() {
  static std::once_flag once;
  std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct OutMsg {
  unsigned int flags = 0;
  std::vector<uint8_t> data;
  size_t offset = 0;
};

struct ConnKey {
  uint64_t generation = 0;
  uint64_t ws_id = 0;
  bool operator==(const ConnKey&) const noexcept = default;
};

struct ConnKeyHash {
  size_t operator()(const ConnKey& k) const noexcept {
    size_t h1 = std::hash<uint64_t>{}(k.generation);
    size_t h2 = std::hash<uint64_t>{}(k.ws_id);
    return h1 ^ (h2 * 0x9e3779b97f4a7c15ULL + 0x9e3779b9ULL + (h1 << 6) + (h1 >> 2));
  }
};

struct WsConn {
  enum class State : uint8_t { Connecting, Open, Closing };

  uint64_t generation = 0;
  uint64_t ws_id = 0;
  State state = State::Connecting;
  CURL* easy = nullptr;
  curl_slist* headers = nullptr;
  curl_socket_t sockfd = CURL_SOCKET_BAD;

  std::string negotiated_protocol;
  std::deque<OutMsg> out_queue;

  bool has_msg = false;
  bool msg_is_binary = false;
  std::vector<uint8_t> msg_buf;
  std::vector<uint8_t> close_buf;

  uint16_t local_close_code = 0;
  std::string local_close_reason;
  std::chrono::steady_clock::time_point close_deadline{};
};

size_t ws_header_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* conn = static_cast<WsConn*>(userdata);
  size_t total = size * nmemb;
  std::string_view line(ptr, total);
  auto colon = line.find(':');
  if (colon != std::string_view::npos) {
    std::string key(line.substr(0, colon));
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    if (key == "sec-websocket-protocol") {
      std::string_view val = line.substr(colon + 1);
      while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
      while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) {
        val.remove_suffix(1);
      }
      conn->negotiated_protocol = std::string(val);
    }
  }
  return total;
}

std::vector<uint8_t> encode_close_payload(uint16_t code, std::string_view reason) {
  std::vector<uint8_t> payload;
  if (code != 0) {
    payload.reserve(2 + reason.size());
    payload.push_back(static_cast<uint8_t>((code >> 8) & 0xFFu));
    payload.push_back(static_cast<uint8_t>(code & 0xFFu));
    payload.insert(payload.end(), reason.begin(), reason.end());
  }
  return payload;
}

}  // namespace

WsCurlManager::WsCurlManager(EventCallback on_event) : on_event_(std::move(on_event)) {}

WsCurlManager::~WsCurlManager() {
  stop();
}

void WsCurlManager::ensure_started_locked() {
  if (started_ || stopped_) return;
  ensure_curl_global_init_ws();
  multi_ = curl_multi_init();
  started_ = true;
  io_thread_ = std::thread([this]() { io_thread_main(); });
}

void WsCurlManager::push_cmd(Cmd cmd, bool start_if_needed) {
  std::lock_guard lock(mu_);
  if (stopped_) return;
  if (!started_) {
    if (!start_if_needed) return;
    ensure_started_locked();
  }
  cmds_.push_back(std::move(cmd));
  if (multi_) {
    curl_multi_wakeup(multi_);
  }
}

void WsCurlManager::connect(uint64_t generation, uint64_t ws_id, WsConnectRequest req) {
  push_cmd(CmdConnect{generation, ws_id, std::move(req)}, /*start_if_needed=*/true);
}

void WsCurlManager::send(uint64_t generation, uint64_t ws_id, WsFrame frame) {
  push_cmd(CmdSend{generation, ws_id, std::move(frame)}, /*start_if_needed=*/false);
}

void WsCurlManager::close(uint64_t generation, uint64_t ws_id, uint16_t code, std::string reason) {
  push_cmd(CmdClose{generation, ws_id, code, std::move(reason)}, /*start_if_needed=*/false);
}

void WsCurlManager::cancel_generation(uint64_t generation) {
  push_cmd(CmdCancelGen{generation}, /*start_if_needed=*/false);
}

void WsCurlManager::stop() {
  {
    std::lock_guard lock(mu_);
    if (stopped_) return;
    stopped_ = true;
    if (!started_) return;
    cmds_.push_back(CmdStop{});
    if (multi_) {
      curl_multi_wakeup(multi_);
    }
  }
  if (io_thread_.joinable()) {
    io_thread_.join();
  }
  if (multi_) {
    curl_multi_cleanup(multi_);
    multi_ = nullptr;
  }
}

void WsCurlManager::io_thread_main() {
  std::unordered_map<ConnKey, std::unique_ptr<WsConn>, ConnKeyHash> conns;

  auto emit = [&](uint64_t gen, WsEvent ev) {
    if (on_event_) on_event_(gen, std::move(ev));
  };

  auto emit_error_and_close = [&](const WsConn& c, std::string msg, uint16_t code = 1006) {
    WsEvent err_ev;
    err_ev.kind = WsEvent::Kind::Error;
    err_ev.ws_id = c.ws_id;
    err_ev.error = msg;
    emit(c.generation, std::move(err_ev));

    WsEvent cls_ev;
    cls_ev.kind = WsEvent::Kind::Close;
    cls_ev.ws_id = c.ws_id;
    cls_ev.close_code = code;
    cls_ev.close_reason = std::move(msg);
    cls_ev.was_clean = false;
    emit(c.generation, std::move(cls_ev));
  };

  auto destroy_conn = [&](ConnKey key) {
    auto it = conns.find(key);
    if (it == conns.end()) return;
    auto& c = it->second;
    if (c->easy) {
      curl_multi_remove_handle(multi_, c->easy);
      curl_easy_cleanup(c->easy);
      c->easy = nullptr;
    }
    if (c->headers) {
      curl_slist_free_all(c->headers);
      c->headers = nullptr;
    }
    conns.erase(it);
  };

  auto flush_sends = [&](WsConn& c) -> bool {
    while (!c.out_queue.empty()) {
      auto& msg = c.out_queue.front();
      size_t rem = msg.data.size() - msg.offset;
      const void* ptr = rem > 0 ? static_cast<const void*>(msg.data.data() + msg.offset)
                                : static_cast<const void*>("");
      size_t sent = 0;
      CURLcode rc = curl_ws_send(c.easy, ptr, rem, &sent, 0, msg.flags);
      if (rc == CURLE_AGAIN) {
        return true;
      }
      if (rc != CURLE_OK) {
        if (c.state == WsConn::State::Open) {
          emit_error_and_close(c, curl_easy_strerror(rc));
        } else {
          WsEvent cls_ev;
          cls_ev.kind = WsEvent::Kind::Close;
          cls_ev.ws_id = c.ws_id;
          cls_ev.close_code = 1006;
          cls_ev.was_clean = false;
          emit(c.generation, std::move(cls_ev));
        }
        return false;
      }
      msg.offset += sent;
      if (msg.offset >= msg.data.size()) {
        c.out_queue.pop_front();
      } else if (sent == 0) {
        return true;
      }
    }
    return true;
  };

  auto drain_recvs = [&](WsConn& c) -> bool {
    uint8_t buf[16384];
    for (;;) {
      size_t nread = 0;
      const curl_ws_frame* meta = nullptr;
      CURLcode rc = curl_ws_recv(c.easy, buf, sizeof(buf), &nread, &meta);
      if (rc == CURLE_AGAIN) {
        return true;
      }
      if (rc != CURLE_OK) {
        if (c.state == WsConn::State::Closing) {
          WsEvent cls_ev;
          cls_ev.kind = WsEvent::Kind::Close;
          cls_ev.ws_id = c.ws_id;
          cls_ev.close_code = c.local_close_code != 0 ? c.local_close_code : 1005;
          cls_ev.close_reason = c.local_close_reason;
          cls_ev.was_clean = false;
          emit(c.generation, std::move(cls_ev));
        } else {
          emit_error_and_close(c, curl_easy_strerror(rc));
        }
        return false;
      }

      if (!meta) {
        if (nread == 0) {
          WsEvent cls_ev;
          cls_ev.kind = WsEvent::Kind::Close;
          cls_ev.ws_id = c.ws_id;
          cls_ev.close_code = 1006;
          cls_ev.was_clean = false;
          emit(c.generation, std::move(cls_ev));
          return false;
        }
        continue;
      }

      if (meta->flags & (CURLWS_PING | CURLWS_PONG)) {
        continue;
      }

      if (meta->flags & CURLWS_CLOSE) {
        if (nread > 0) {
          c.close_buf.insert(c.close_buf.end(), buf, buf + nread);
        }
        if (meta->bytesleft == 0) {
          uint16_t code = 1005;
          std::string reason;
          if (c.close_buf.size() >= 2) {
            code = static_cast<uint16_t>((static_cast<uint16_t>(c.close_buf[0]) << 8) |
                                         static_cast<uint16_t>(c.close_buf[1]));
            if (c.close_buf.size() > 2) {
              reason.assign(
                  reinterpret_cast<const char*>(c.close_buf.data() + 2), c.close_buf.size() - 2);
            }
          }
          if (c.state == WsConn::State::Open) {
            // Echo close frame back best-effort.
            auto echo = encode_close_payload(code == 1005 ? 0 : code, reason);
            size_t sent = 0;
            const void* ptr =
                echo.empty() ? static_cast<const void*>("") : static_cast<const void*>(echo.data());
            (void)curl_ws_send(c.easy, ptr, echo.size(), &sent, 0, CURLWS_CLOSE);
          }
          WsEvent cls_ev;
          cls_ev.kind = WsEvent::Kind::Close;
          cls_ev.ws_id = c.ws_id;
          cls_ev.close_code = code;
          cls_ev.close_reason = std::move(reason);
          cls_ev.was_clean = true;
          emit(c.generation, std::move(cls_ev));
          return false;
        }
        continue;
      }

      if (!c.has_msg) {
        c.has_msg = true;
        c.msg_is_binary = (meta->flags & CURLWS_BINARY) != 0;
        c.msg_buf.clear();
      }
      if (nread > 0) {
        c.msg_buf.insert(c.msg_buf.end(), buf, buf + nread);
      }
      if (meta->bytesleft == 0 && !(meta->flags & CURLWS_CONT)) {
        WsEvent msg_ev;
        msg_ev.kind = WsEvent::Kind::Message;
        msg_ev.ws_id = c.ws_id;
        msg_ev.is_binary = c.msg_is_binary;
        msg_ev.payload = std::move(c.msg_buf);
        c.has_msg = false;
        c.msg_buf.clear();
        emit(c.generation, std::move(msg_ev));
      }
    }
  };

  bool should_exit = false;
  while (!should_exit) {
    // 1. Drain commands from Engine thread
    std::deque<Cmd> local_cmds;
    {
      std::lock_guard lock(mu_);
      local_cmds.swap(cmds_);
    }

    for (auto& cmd : local_cmds) {
      if (std::holds_alternative<CmdStop>(cmd)) {
        should_exit = true;
        break;
      }
      if (auto* cc = std::get_if<CmdConnect>(&cmd)) {
        auto conn = std::make_unique<WsConn>();
        conn->generation = cc->generation;
        conn->ws_id = cc->ws_id;
        conn->easy = curl_easy_init();
        if (!conn->easy) {
          emit_error_and_close(*conn, "curl_easy_init failed");
          continue;
        }

        curl_easy_setopt(conn->easy, CURLOPT_URL, cc->req.url.c_str());
        curl_easy_setopt(conn->easy, CURLOPT_CONNECT_ONLY, 2L);
        curl_easy_setopt(conn->easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(conn->easy, CURLOPT_CONNECTTIMEOUT_MS, 15000L);
        curl_easy_setopt(conn->easy, CURLOPT_HEADERFUNCTION, &ws_header_cb);
        curl_easy_setopt(conn->easy, CURLOPT_HEADERDATA, conn.get());
        curl_easy_setopt(conn->easy, CURLOPT_PRIVATE, conn.get());

        if (!cc->req.unix_socket_path.empty()) {
          curl_easy_setopt(
              conn->easy, CURLOPT_UNIX_SOCKET_PATH, cc->req.unix_socket_path.c_str());
        }

        if (!cc->req.protocols.empty()) {
          std::string proto_hdr = "Sec-WebSocket-Protocol: ";
          for (size_t i = 0; i < cc->req.protocols.size(); ++i) {
            if (i > 0) proto_hdr += ", ";
            proto_hdr += cc->req.protocols[i];
          }
          conn->headers = curl_slist_append(conn->headers, proto_hdr.c_str());
        }
        for (const auto& [k, v] : cc->req.headers) {
          std::string line = k + ": " + v;
          conn->headers = curl_slist_append(conn->headers, line.c_str());
        }
        if (conn->headers) {
          curl_easy_setopt(conn->easy, CURLOPT_HTTPHEADER, conn->headers);
        }

        CURLMcode mrc = curl_multi_add_handle(multi_, conn->easy);
        if (mrc != CURLM_OK) {
          emit_error_and_close(*conn, curl_multi_strerror(mrc));
          curl_easy_cleanup(conn->easy);
          if (conn->headers) curl_slist_free_all(conn->headers);
          continue;
        }
        ConnKey key{cc->generation, cc->ws_id};
        destroy_conn(key);
        conns[key] = std::move(conn);
      } else if (auto* cs = std::get_if<CmdSend>(&cmd)) {
        ConnKey key{cs->generation, cs->ws_id};
        auto it = conns.find(key);
        if (it == conns.end()) continue;
        auto& c = *it->second;
        if (c.state != WsConn::State::Open) continue;
        OutMsg om;
        om.flags = cs->frame.is_binary ? CURLWS_BINARY : CURLWS_TEXT;
        om.data = std::move(cs->frame.data);
        c.out_queue.push_back(std::move(om));
        if (!flush_sends(c)) {
          destroy_conn(key);
        }
      } else if (auto* cl = std::get_if<CmdClose>(&cmd)) {
        ConnKey key{cl->generation, cl->ws_id};
        auto it = conns.find(key);
        if (it == conns.end()) continue;
        auto& c = *it->second;
        if (c.state == WsConn::State::Connecting) {
          WsEvent cls_ev;
          cls_ev.kind = WsEvent::Kind::Close;
          cls_ev.ws_id = c.ws_id;
          cls_ev.close_code = cl->code != 0 ? cl->code : 1000;
          cls_ev.close_reason = cl->reason;
          cls_ev.was_clean = false;
          emit(c.generation, std::move(cls_ev));
          destroy_conn(key);
        } else if (c.state == WsConn::State::Open) {
          c.state = WsConn::State::Closing;
          c.local_close_code = cl->code;
          c.local_close_reason = cl->reason;
          c.close_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
          OutMsg om;
          om.flags = CURLWS_CLOSE;
          om.data = encode_close_payload(cl->code, cl->reason);
          c.out_queue.push_back(std::move(om));
          if (!flush_sends(c)) {
            destroy_conn(key);
          }
        }
      } else if (auto* cg = std::get_if<CmdCancelGen>(&cmd)) {
        std::vector<ConnKey> to_kill;
        for (const auto& [key, c] : conns) {
          if (c->generation == cg->generation) to_kill.push_back(key);
        }
        for (ConnKey key : to_kill) {
          destroy_conn(key);
        }
      }
    }

    if (should_exit) break;

    // 2. Drive pending handshakes via curl_multi_perform
    int still_running = 0;
    curl_multi_perform(multi_, &still_running);

    int msgs_left = 0;
    while (CURLMsg* msg = curl_multi_info_read(multi_, &msgs_left)) {
      if (msg->msg != CURLMSG_DONE) continue;
      WsConn* conn_ptr = nullptr;
      curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &conn_ptr);
      if (!conn_ptr) continue;
      ConnKey key{conn_ptr->generation, conn_ptr->ws_id};
      auto it = conns.find(key);
      if (it == conns.end()) continue;
      auto& c = *it->second;
      if (c.state != WsConn::State::Connecting) continue;

      CURLcode rc = msg->data.result;
      if (rc != CURLE_OK) {
        emit_error_and_close(c, curl_easy_strerror(rc));
        destroy_conn(key);
        continue;
      }

      long http_code = 0;
      curl_easy_getinfo(c.easy, CURLINFO_RESPONSE_CODE, &http_code);
      if (http_code != 101) {
        emit_error_and_close(c, "WebSocket handshake failed with HTTP " + std::to_string(http_code));
        destroy_conn(key);
        continue;
      }

      curl_socket_t sock = CURL_SOCKET_BAD;
      curl_easy_getinfo(c.easy, CURLINFO_ACTIVESOCKET, &sock);
      if (sock == CURL_SOCKET_BAD) {
        emit_error_and_close(c, "WebSocket active socket unavailable");
        destroy_conn(key);
        continue;
      }

      c.sockfd = sock;
      c.state = WsConn::State::Open;

      WsEvent open_ev;
      open_ev.kind = WsEvent::Kind::Open;
      open_ev.ws_id = c.ws_id;
      open_ev.protocol = c.negotiated_protocol;
      emit(c.generation, std::move(open_ev));

      // Drain any frames that arrived in the same packet as HTTP 101 headers.
      if (!drain_recvs(c)) {
        destroy_conn(key);
      }
    }

    // 3. Build extra_fds for all active Open/Closing sockets and wait in curl_multi_poll
    std::vector<curl_waitfd> wait_fds;
    std::vector<ConnKey> wait_keys;
    bool has_closing = false;
    wait_fds.reserve(conns.size());
    wait_keys.reserve(conns.size());
    for (const auto& [key, c] : conns) {
      if ((c->state == WsConn::State::Open || c->state == WsConn::State::Closing) &&
          c->sockfd != CURL_SOCKET_BAD) {
        curl_waitfd wf{};
        wf.fd = c->sockfd;
        wf.events = CURL_WAIT_POLLIN;
        if (!c->out_queue.empty()) wf.events |= CURL_WAIT_POLLOUT;
        wait_fds.push_back(wf);
        wait_keys.push_back(key);
        if (c->state == WsConn::State::Closing) has_closing = true;
      }
    }

    int timeout_ms = has_closing ? 100 : 500;
    int numfds = 0;
    curl_multi_poll(multi_,
                    wait_fds.empty() ? nullptr : wait_fds.data(),
                    static_cast<unsigned int>(wait_fds.size()),
                    timeout_ms,
                    &numfds);

    // 4. Service readable/writable active sockets
    for (size_t i = 0; i < wait_fds.size(); ++i) {
      ConnKey key = wait_keys[i];
      auto it = conns.find(key);
      if (it == conns.end()) continue;
      auto& c = *it->second;
      short revents = wait_fds[i].revents;

      if ((revents & CURL_WAIT_POLLOUT) && !c.out_queue.empty()) {
        if (!flush_sends(c)) {
          destroy_conn(key);
          continue;
        }
      }
      if (revents != 0) {
        if (!drain_recvs(c)) {
          destroy_conn(key);
          continue;
        }
      }
    }

    // 5. Enforce close handshake timeout on Closing sockets
    if (has_closing) {
      auto now = std::chrono::steady_clock::now();
      std::vector<ConnKey> timed_out;
      for (const auto& [key, c] : conns) {
        if (c->state == WsConn::State::Closing && now >= c->close_deadline) {
          timed_out.push_back(key);
        }
      }
      for (ConnKey key : timed_out) {
        auto it = conns.find(key);
        if (it == conns.end()) continue;
        WsEvent cls_ev;
        cls_ev.kind = WsEvent::Kind::Close;
        cls_ev.ws_id = it->second->ws_id;
        cls_ev.close_code =
            it->second->local_close_code != 0 ? it->second->local_close_code : 1006;
        cls_ev.close_reason = it->second->local_close_reason;
        cls_ev.was_clean = false;
        emit(it->second->generation, std::move(cls_ev));
        destroy_conn(key);
      }
    }
  }

  // Cleanup all remaining handles before thread exits (zero leaks on abrupt stop!).
  std::vector<ConnKey> remaining;
  remaining.reserve(conns.size());
  for (const auto& [key, _] : conns) remaining.push_back(key);
  for (ConnKey key : remaining) destroy_conn(key);
}

}  // namespace cppsh::detail
