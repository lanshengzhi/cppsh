#include <doctest/doctest.h>

#include "cppsh/engine/engine.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace cppsh;

namespace {

std::string find_text_in_batch(const MountBatch& batch) {
  std::string out;
  for (const auto& item : batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout) out = tl->layout->content.plain_text();
    }
  }
  return out;
}

std::string make_chunked(std::string_view data) {
  std::ostringstream oss;
  oss << std::hex << data.size() << "\r\n";
  oss << data << "\r\n";
  return oss.str();
}

class Gate {
 public:
  void open() {
    {
      std::lock_guard lock(mu_);
      opened_ = true;
    }
    cv_.notify_all();
  }

  bool wait(std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
    std::unique_lock lock(mu_);
    return cv_.wait_for(lock, timeout, [this]() { return opened_; });
  }

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  bool opened_ = false;
};

class LoopbackHttpServer {
 public:
  struct Request {
    std::string method;
    std::string path;
    std::unordered_map<std::string, std::string> headers;
    std::string body;
  };

  class Connection {
   public:
    Connection(int fd, std::atomic<bool>& server_stop) : fd_(fd), server_stop_(server_stop) {}
    ~Connection() { close_now(); }

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    bool send_all(std::string_view data) {
      size_t off = 0;
      while (off < data.size()) {
        ssize_t n = ::send(fd_, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
      }
      return true;
    }

    // Waits until client closes the TCP connection (EOF/RST) or server stops or timeout expires.
    // Returns true if peer closed the connection before timeout.
    bool wait_until_closed(std::chrono::milliseconds timeout) {
      auto deadline = std::chrono::steady_clock::now() + timeout;
      while (!server_stop_.load(std::memory_order_relaxed)) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        int poll_ms = static_cast<int>(std::min<int64_t>(rem_ms, 25));
        struct pollfd pfd{};
        pfd.fd = fd_;
        pfd.events = POLLIN | POLLHUP | POLLERR;
        int rc = ::poll(&pfd, 1, poll_ms);
        if (rc > 0) {
          char buf[64];
          ssize_t n = ::recv(fd_, buf, sizeof(buf), MSG_DONTWAIT);
          if (n == 0) return true;
          if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return true;
        }
      }
      return false;
    }

    bool server_stopping() const noexcept {
      return server_stop_.load(std::memory_order_relaxed);
    }

    void close_now() {
      if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
        fd_ = -1;
      }
    }

   private:
    int fd_ = -1;
    std::atomic<bool>& server_stop_;
  };

  using Handler = std::function<void(const Request&, Connection&)>;

  explicit LoopbackHttpServer(Handler handler) : handler_(std::move(handler)) {
    REQUIRE(::pipe(wake_pipe_) == 0);
    ::fcntl(wake_pipe_[0], F_SETFL, O_NONBLOCK);
    ::fcntl(wake_pipe_[1], F_SETFL, O_NONBLOCK);

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(listen_fd_ >= 0);
    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    REQUIRE(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    REQUIRE(::listen(listen_fd_, 32) == 0);

    socklen_t len = sizeof(addr);
    REQUIRE(::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
    port_ = ntohs(addr.sin_port);

    accept_thread_ = std::thread([this]() { accept_loop(); });
  }

  ~LoopbackHttpServer() { stop(); }

  void stop() {
    if (stopped_.exchange(true)) return;
    char b = 1;
    ssize_t ignored = ::write(wake_pipe_[1], &b, 1);
    (void)ignored;
    if (accept_thread_.joinable()) accept_thread_.join();

    std::vector<std::thread> to_join;
    {
      std::lock_guard lock(conn_mu_);
      to_join = std::move(conn_threads_);
    }
    for (auto& t : to_join) {
      if (t.joinable()) t.join();
    }
    if (listen_fd_ >= 0) {
      ::close(listen_fd_);
      listen_fd_ = -1;
    }
    if (wake_pipe_[0] >= 0) ::close(wake_pipe_[0]);
    if (wake_pipe_[1] >= 0) ::close(wake_pipe_[1]);
    wake_pipe_[0] = wake_pipe_[1] = -1;
  }

  std::string url(std::string_view path) const {
    return "http://127.0.0.1:" + std::to_string(port_) + std::string(path);
  }

 private:
  void accept_loop() {
    while (!stopped_.load(std::memory_order_relaxed)) {
      struct pollfd pfds[2]{};
      pfds[0].fd = listen_fd_;
      pfds[0].events = POLLIN;
      pfds[1].fd = wake_pipe_[0];
      pfds[1].events = POLLIN;
      int rc = ::poll(pfds, 2, 100);
      if (rc <= 0) continue;
      if (pfds[1].revents & POLLIN) break;
      if (pfds[0].revents & POLLIN) {
        int cfd = ::accept(listen_fd_, nullptr, nullptr);
        if (cfd < 0) continue;
        std::lock_guard lock(conn_mu_);
        if (stopped_.load(std::memory_order_relaxed)) {
          ::close(cfd);
          break;
        }
        conn_threads_.emplace_back([this, cfd]() { handle_client(cfd); });
      }
    }
  }

  void handle_client(int cfd) {
    Connection conn(cfd, stopped_);
    std::string raw;
    char buf[4096];
    size_t header_end = std::string::npos;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (header_end == std::string::npos && !stopped_.load(std::memory_order_relaxed)) {
      if (std::chrono::steady_clock::now() >= deadline) return;
      struct pollfd pfd{};
      pfd.fd = cfd;
      pfd.events = POLLIN;
      int rc = ::poll(&pfd, 1, 50);
      if (rc <= 0) continue;
      ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
      if (n <= 0) return;
      raw.append(buf, static_cast<size_t>(n));
      header_end = raw.find("\r\n\r\n");
    }
    if (header_end == std::string::npos) return;

    Request req;
    std::istringstream iss(raw.substr(0, header_end));
    std::string req_line;
    std::getline(iss, req_line);
    if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();
    {
      std::istringstream ls(req_line);
      ls >> req.method >> req.path;
    }
    std::string line;
    size_t content_len = 0;
    while (std::getline(iss, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      auto colon = line.find(':');
      if (colon != std::string::npos) {
        std::string k = line.substr(0, colon);
        for (char& ch : k) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::string v = line.substr(colon + 1);
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(0, 1);
        if (k == "content-length") {
          content_len = static_cast<size_t>(std::stoul(v));
        }
        req.headers[std::move(k)] = std::move(v);
      }
    }
    req.body = raw.substr(header_end + 4);
    while (req.body.size() < content_len && !stopped_.load(std::memory_order_relaxed)) {
      struct pollfd pfd{};
      pfd.fd = cfd;
      pfd.events = POLLIN;
      int rc = ::poll(&pfd, 1, 50);
      if (rc <= 0) continue;
      ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.body.append(buf, static_cast<size_t>(n));
    }

    handler_(req, conn);
  }

  Handler handler_;
  int listen_fd_ = -1;
  int wake_pipe_[2] = {-1, -1};
  uint16_t port_ = 0;
  std::atomic<bool> stopped_{false};
  std::thread accept_thread_;
  std::mutex conn_mu_;
  std::vector<std::thread> conn_threads_;
};

class EngineTextObserver {
 public:
  Engine::MountSink mount_sink() {
    return [this](MountBatch batch) {
      std::lock_guard lock(mu_);
      for (const auto& item : batch.items) {
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout) {
            latest_ = tl->layout->content.plain_text();
            history_.push_back(latest_);
          }
        }
      }
      cv_.notify_all();
    };
  }

  Engine::ErrorSink error_sink() {
    return [this](std::string err) {
      std::lock_guard lock(mu_);
      errors_.push_back(std::move(err));
      cv_.notify_all();
    };
  }

  bool wait_for_contains(std::string_view needle,
                         std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
    std::unique_lock lock(mu_);
    return cv_.wait_for(lock, timeout, [&]() {
      return latest_.find(needle) != std::string::npos || !errors_.empty();
    }) && latest_.find(needle) != std::string::npos;
  }

  std::string latest() {
    std::lock_guard lock(mu_);
    return latest_;
  }

  std::vector<std::string> errors() {
    std::lock_guard lock(mu_);
    return errors_;
  }

 private:
  std::mutex mu_;
  std::condition_variable cv_;
  std::string latest_;
  std::vector<std::string> history_;
  std::vector<std::string> errors_;
};

}  // namespace

TEST_CASE("Streaming fetch (HeadlessEngine): AbortSignal pre-aborted & invalid signal handling") {
  std::atomic<int> transport_calls{0};
  HeadlessEngine::Options opts;
  opts.http_transport = [&](const HttpRequest&) {
    transport_calls.fetch_add(1, std::memory_order_relaxed);
    HttpResponse resp;
    resp.ok = true;
    resp.status = 200;
    resp.status_text = "OK";
    resp.body = "should-not-run";
    return resp;
  };

  constexpr const char* kScript = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";

const out = signal("pending");

(async () => {
  const results = [];

  // 1. Pre-aborted default AbortError
  const ac1 = new AbortController();
  ac1.abort();
  try {
    await fetch("http://127.0.0.1/pre-aborted", { signal: ac1.signal });
    results.push("unexpected-resolve-1");
  } catch (e) {
    results.push("1:" + e.name);
  }

  // 2. Pre-aborted with custom reason
  const ac2 = new AbortController();
  ac2.abort("custom-stop");
  try {
    await fetch("http://127.0.0.1/custom-reason", { signal: ac2.signal });
    results.push("unexpected-resolve-2");
  } catch (e) {
    results.push("2:" + String(e));
  }

  // 3. Invalid signal option rejects with TypeError
  try {
    await fetch("http://127.0.0.1/bad-signal", { signal: {} });
    results.push("unexpected-resolve-3");
  } catch (e) {
    results.push("3:" + e.name);
  }

  out.set(results.join("|"));
})();

mount(() => {
  const t = element("text");
  insert(t, () => out());
  return t;
});
)js";

  HeadlessEngine engine(std::move(opts));
  auto res = engine.load_module(kScript, "abort_pre.js");
  REQUIRE_MESSAGE(res.js.ok, res.js.error);
  CHECK(transport_calls.load() == 0);
  CHECK(find_text_in_batch(res.batch) == "1:AbortError|2:custom-stop|3:TypeError");
}

TEST_CASE("Streaming fetch (HeadlessEngine): body.getReader, for-await, bytes, arrayBuffer, text, json, bodyUsed") {
  HeadlessEngine::Options opts;
  opts.http_transport = [](const HttpRequest& req) {
    HttpResponse resp;
    resp.ok = true;
    resp.status = 200;
    resp.status_text = "OK";
    resp.headers["content-type"] = "text/plain";
    if (req.url.find("/json") != std::string::npos) {
      resp.headers["content-type"] = "application/json";
      resp.body = R"({"hello":"世界","n":7})";
    } else if (req.url.find("/bin") != std::string::npos) {
      resp.body = std::string("\x01\x02\x03\xfe", 4);
    } else {
      resp.body = "hello UTF-8 🚀 stream";
    }
    return resp;
  };

  constexpr const char* kScript = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";

const out = signal("pending");

(async () => {
  const parts = [];

  // 1. body.getReader()
  const r1 = await fetch("http://mock.local/text");
  parts.push("u0:" + r1.bodyUsed + ",l0:" + r1.body.locked);
  const reader = r1.body.getReader();
  parts.push("u1:" + r1.bodyUsed + ",l1:" + r1.body.locked);
  const c1 = await reader.read();
  const c2 = await reader.read();
  const dec = new TextDecoder();
  parts.push("r1:" + dec.decode(c1.value) + ":done=" + c1.done + "," + c2.done);

  // Double-consumption rejected
  try {
    await r1.text();
    parts.push("double:bad");
  } catch (e) {
    parts.push("double:" + e.name);
  }

  // 2. for await (const chunk of res.body) + URL object accepted by fetch()
  const r2 = await fetch(new URL("http://mock.local/text"));
  const chunks = [];
  for await (const chunk of r2.body) {
    chunks.push(dec.decode(chunk, { stream: true }));
  }
  chunks.push(dec.decode());
  parts.push("fa:" + chunks.join(""));

  // 3. bytes() & arrayBuffer() on binary payload
  const r3 = await fetch("http://mock.local/bin");
  const u8 = await r3.bytes();
  parts.push("bytes:" + u8.length + ":" + u8[0] + "," + u8[3]);

  const r4 = await fetch("http://mock.local/bin");
  const ab = await r4.arrayBuffer();
  const view = new Uint8Array(ab);
  parts.push("ab:" + ab.byteLength + ":" + view[1] + "," + view[2]);

  // 4. Existing .json() and .text() preserved
  const r5 = await fetch("http://mock.local/json");
  const obj = await r5.json();
  parts.push("json:" + obj.hello + ":" + obj.n);

  const r6 = await fetch("http://mock.local/text");
  parts.push("txt:" + (await r6.text()));

  out.set(parts.join("|"));
})().catch((e) => out.set("ERR:" + String(e)));

mount(() => {
  const t = element("text");
  insert(t, () => out());
  return t;
});
)js";

  HeadlessEngine engine(std::move(opts));
  auto res = engine.load_module(kScript, "stream_api.js");
  REQUIRE_MESSAGE(res.js.ok, res.js.error);
  CHECK(find_text_in_batch(res.batch) ==
        "u0:false,l0:false|u1:true,l1:true|r1:hello UTF-8 🚀 stream:done=false,true|"
        "double:TypeError|fa:hello UTF-8 🚀 stream|bytes:4:1,254|ab:4:2,3|"
        "json:世界:7|txt:hello UTF-8 🚀 stream");
}

TEST_CASE("Streaming fetch (Engine): real-time incremental SSE chunk delivery & split UTF-8") {
  Gate send_chunk1;
  Gate send_chunk2;
  Gate send_eof;

  LoopbackHttpServer server([&](const LoopbackHttpServer::Request& req,
                                LoopbackHttpServer::Connection& conn) {
    if (req.path == "/sse") {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Cache-Control: no-cache\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      if (!send_chunk1.wait(std::chrono::milliseconds(3000))) return;
      // Split 4-byte UTF-8 rocket emoji 🚀 (F0 9F 9A 80) across two network chunks!
      std::string c1 = "data: hello ";
      c1.push_back(static_cast<char>(0xF0));
      c1.push_back(static_cast<char>(0x9F));
      conn.send_all(make_chunked(c1));

      if (!send_chunk2.wait(std::chrono::milliseconds(3000))) return;
      std::string c2;
      c2.push_back(static_cast<char>(0x9A));
      c2.push_back(static_cast<char>(0x80));
      c2 += "\n\ndata: world\n\n";
      conn.send_all(make_chunked(c2));

      if (!send_eof.wait(std::chrono::milliseconds(3000))) return;
      conn.send_all("0\r\n\r\n");
    } else if (req.path == "/json") {
      std::string body = R"({"ok":true,"count":99})";
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: application/json\r\n"
          "Content-Length: " + std::to_string(body.size()) + "\r\n"
          "\r\n" + body);
    }
  });

  EngineTextObserver obs;
  Engine::Config cfg;
  cfg.on_mount = obs.mount_sink();
  cfg.on_error = obs.error_sink();

  std::string script =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, insert } from 'cppsh:rt';\n"
      "const status = signal('init');\n"
      "(async () => {\n"
      "  const res = await fetch('" + server.url("/sse") + "');\n"
      "  status.set('HDR:' + res.status + ':' + res.headers['content-type']);\n"
      "  const dec = new TextDecoder();\n"
      "  let acc = '';\n"
      "  let n = 0;\n"
      "  for await (const chunk of res.body) {\n"
      "    n++;\n"
      "    acc += dec.decode(chunk, { stream: true });\n"
      "    status.set('CHUNK' + n + ':' + acc);\n"
      "  }\n"
      "  acc += dec.decode();\n"
      "  const jr = await fetch('" + server.url("/json") + "');\n"
      "  const j = await jr.json();\n"
      "  status.set('DONE:' + acc + '|JSON:' + j.count);\n"
      "})();\n"
      "mount(() => { const t = element('text'); insert(t, () => status()); return t; });\n";

  {
    Engine engine(std::move(cfg));
    engine.load_module(script, "sse_live.js");

    // 1. Headers MUST resolve BEFORE server sends chunk 1!
    bool got_hdr = obs.wait_for_contains("HDR:200:text/event-stream", std::chrono::milliseconds(1500));
    if (!got_hdr) {
      // Unblock server gates so server threads exit cleanly on failure.
      send_chunk1.open();
      send_chunk2.open();
      send_eof.open();
    }
    REQUIRE_MESSAGE(got_hdr, "expected headers before chunk 1, got: " << obs.latest());

    // 2. Release chunk 1 -> MUST be delivered BEFORE chunk 2 is sent!
    send_chunk1.open();
    bool got_c1 = obs.wait_for_contains("CHUNK1:data: hello ", std::chrono::milliseconds(1500));
    if (!got_c1) {
      send_chunk2.open();
      send_eof.open();
    }
    REQUIRE_MESSAGE(got_c1, "expected chunk 1 before chunk 2, got: " << obs.latest());

    // 3. Release chunk 2 -> emoji reassembles cleanly across chunk boundary!
    send_chunk2.open();
    bool got_c2 = obs.wait_for_contains("data: hello 🚀\n\ndata: world\n\n",
                                        std::chrono::milliseconds(1500));
    if (!got_c2) send_eof.open();
    REQUIRE_MESSAGE(got_c2, "expected reassembled UTF-8 chunk 2, got: " << obs.latest());

    // 4. Release EOF -> stream closes cleanly and subsequent .json() fetch succeeds!
    send_eof.open();
    REQUIRE_MESSAGE(
        obs.wait_for_contains("DONE:data: hello 🚀\n\ndata: world\n\n|JSON:99",
                              std::chrono::milliseconds(2000)),
        "expected DONE + JSON:99, got: " << obs.latest());
    CHECK(obs.errors().empty());
    engine.stop();
  }
  server.stop();
}

TEST_CASE("Streaming fetch (Engine): AbortController pre-header, mid-stream, timeout, reader.cancel & for-await break") {
  Gate hang_connected;
  std::atomic<bool> hang_closed{false};
  std::atomic<bool> mid_closed{false};
  std::atomic<bool> timeout_closed{false};
  std::atomic<bool> break_closed{false};
  std::atomic<bool> cancel_closed{false};

  LoopbackHttpServer server([&](const LoopbackHttpServer::Request& req,
                                LoopbackHttpServer::Connection& conn) {
    if (req.path == "/hang") {
      hang_connected.open();
      hang_closed.store(conn.wait_until_closed(std::chrono::milliseconds(3000)));
    } else if (req.path == "/mid") {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("data: first\n\n"));
      mid_closed.store(conn.wait_until_closed(std::chrono::milliseconds(3000)));
    } else if (req.path == "/timeout") {
      timeout_closed.store(conn.wait_until_closed(std::chrono::milliseconds(3000)));
    } else if (req.path == "/break") {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("data: one\n\n"));
      break_closed.store(conn.wait_until_closed(std::chrono::milliseconds(3000)));
    } else if (req.path == "/cancel") {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("data: alpha\n\n"));
      cancel_closed.store(conn.wait_until_closed(std::chrono::milliseconds(3000)));
    }
  });

  EngineTextObserver obs;
  NodeId abort_btn_id = kInvalidNodeId;
  std::mutex btn_mu;
  std::condition_variable btn_cv;

  Engine::Config cfg;
  cfg.on_mount = [&](MountBatch batch) {
    {
      std::lock_guard lock(btn_mu);
      for (const auto& item : batch.items) {
        if (auto* em = std::get_if<MountSetEventMask>(&item)) {
          if (em->mask.has(EventMask::kPress)) abort_btn_id = em->id;
        }
      }
    }
    btn_cv.notify_all();
    obs.mount_sink()(std::move(batch));
  };
  cfg.on_error = obs.error_sink();

  std::string script =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, prop, append, insert } from 'cppsh:rt';\n"
      "const out = signal('start');\n"
      "const preAc = new AbortController();\n"
      "const midAc = new AbortController();\n"
      "let phase = 0;\n"
      "const results = [];\n"
      "(async () => {\n"
      "  // 1. Pre-header abort\n"
      "  try {\n"
      "    await fetch('" + server.url("/hang") + "', { signal: preAc.signal });\n"
      "    results.push('1:BAD');\n"
      "  } catch (e) {\n"
      "    results.push('1:' + (e instanceof DOMException) + ':' + e.name);\n"
      "  }\n"
      "  out.set('PHASE1:' + results.join('|'));\n"
      "\n"
      "  // 2. Mid-stream abort with custom reason\n"
      "  const res2 = await fetch('" + server.url("/mid") + "', { signal: midAc.signal });\n"
      "  const reader2 = res2.body.getReader();\n"
      "  const closedP = reader2.closed.catch((r) => String(r));\n"
      "  const first = await reader2.read();\n"
      "  const dec = new TextDecoder();\n"
      "  out.set('MID_READY:' + dec.decode(first.value));\n"
      "  try {\n"
      "    await reader2.read();\n"
      "    results.push('2:BAD');\n"
      "  } catch (e) {\n"
      "    results.push('2:' + String(e) + ':closed=' + (await closedP));\n"
      "  }\n"
      "\n"
      "  // 3. AbortSignal.timeout(80)\n"
      "  try {\n"
      "    await fetch('" + server.url("/timeout") + "', { signal: AbortSignal.timeout(80) });\n"
      "    results.push('3:BAD');\n"
      "  } catch (e) {\n"
      "    results.push('3:' + (e instanceof DOMException) + ':' + e.name);\n"
      "  }\n"
      "\n"
      "  // 4. break inside for-await cancels server stream\n"
      "  const res4 = await fetch('" + server.url("/break") + "');\n"
      "  for await (const chunk of res4.body) {\n"
      "    results.push('4:' + dec.decode(chunk).trim());\n"
      "    break;\n"
      "  }\n"
      "\n"
      "  // 5. reader.cancel() cancels server stream & resolves closed\n"
      "  const res5 = await fetch('" + server.url("/cancel") + "');\n"
      "  const reader5 = res5.body.getReader();\n"
      "  const c5 = await reader5.read();\n"
      "  await reader5.cancel();\n"
      "  await reader5.closed;\n"
      "  results.push('5:' + dec.decode(c5.value).trim());\n"
      "\n"
      "  out.set('ALL:' + results.join('|'));\n"
      "})();\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  prop(root, 'onPress', () => {\n"
      "    phase++;\n"
      "    if (phase === 1) preAc.abort();\n"
      "    else if (phase === 2) midAc.abort('user-cancelled');\n"
      "  });\n"
      "  const t = element('text');\n"
      "  insert(t, () => out());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  {
    Engine engine(std::move(cfg));
    engine.load_module(script, "abort_live.js");

    {
      std::unique_lock lock(btn_mu);
      REQUIRE(btn_cv.wait_for(lock, std::chrono::seconds(2), [&]() {
        return abort_btn_id != kInvalidNodeId;
      }));
    }

    // Wait until /hang has actually connected to the server, then abort pre-header!
    REQUIRE(hang_connected.wait(std::chrono::milliseconds(2000)));
    engine.dispatch_press(abort_btn_id);

    REQUIRE_MESSAGE(obs.wait_for_contains("MID_READY:data: first", std::chrono::milliseconds(2000)),
                    "got: " << obs.latest());

    // Now abort mid-stream while reader2.read() is awaiting chunk 2!
    engine.dispatch_press(abort_btn_id);

    REQUIRE_MESSAGE(obs.wait_for_contains("ALL:", std::chrono::milliseconds(3000)),
                    "got: " << obs.latest());
    CHECK(obs.latest() ==
          "ALL:1:true:AbortError|2:user-cancelled:closed=user-cancelled|"
          "3:true:TimeoutError|4:data: one|5:data: alpha");
    CHECK(obs.errors().empty());
    engine.stop();
  }
  auto wait_flag = [](std::atomic<bool>& flag) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (!flag.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return flag.load();
  };
  CHECK(wait_flag(hang_closed));
  CHECK(wait_flag(mid_closed));
  CHECK(wait_flag(timeout_closed));
  CHECK(wait_flag(break_closed));
  CHECK(wait_flag(cancel_closed));
  server.stop();
}

TEST_CASE("Streaming fetch (Engine): 6 concurrent SSE streams do not starve normal fetches + POST/404/302") {
  constexpr int kStreams = 6;
  std::atomic<int> streams_opened{0};
  Gate release_streams;
  std::mutex post_mu;
  std::string got_post_method;
  std::string got_post_header;
  std::string got_post_body;

  LoopbackHttpServer server([&](const LoopbackHttpServer::Request& req,
                                LoopbackHttpServer::Connection& conn) {
    if (req.path.starts_with("/stream/")) {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("open:" + req.path + "\n"));
      streams_opened.fetch_add(1, std::memory_order_relaxed);
      if (!release_streams.wait(std::chrono::milliseconds(4000))) return;
      conn.send_all(make_chunked("done:" + req.path + "\n"));
      conn.send_all("0\r\n\r\n");
    } else if (req.path == "/normal") {
      std::string body = R"({"fast":true})";
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: application/json\r\n"
          "Content-Length: " + std::to_string(body.size()) + "\r\n"
          "\r\n" + body);
    } else if (req.path == "/post") {
      {
        std::lock_guard lock(post_mu);
        got_post_method = req.method;
        if (auto it = req.headers.find("x-token"); it != req.headers.end()) {
          got_post_header = it->second;
        }
        got_post_body = req.body;
      }
      std::string body = "echo:" + req.body;
      conn.send_all(
          "HTTP/1.1 201 Created\r\n"
          "Content-Length: " + std::to_string(body.size()) + "\r\n"
          "\r\n" + body);
    } else if (req.path == "/missing") {
      std::string body = "nope";
      conn.send_all(
          "HTTP/1.1 404 Not Found\r\n"
          "Content-Length: " + std::to_string(body.size()) + "\r\n"
          "\r\n" + body);
    } else if (req.path == "/redir") {
      conn.send_all(
          "HTTP/1.1 302 Found\r\n"
          "Location: /normal\r\n"
          "Content-Length: 0\r\n"
          "\r\n");
    }
  });

  EngineTextObserver obs;
  Engine::Config cfg;
  cfg.on_mount = obs.mount_sink();
  cfg.on_error = obs.error_sink();

  std::string script =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, insert } from 'cppsh:rt';\n"
      "const out = signal('init');\n"
      "(async () => {\n"
      "  const dec = new TextDecoder();\n"
      "  const readers = [];\n"
      "  for (let i = 0; i < 6; i++) {\n"
      "    const r = await fetch('" + server.url("/stream/") + "' + i);\n"
      "    const rd = r.body.getReader();\n"
      "    await rd.read(); // chunk 1\n"
      "    readers.push(rd);\n"
      "  }\n"
      "  // All 6 SSE streams are now open & idle! Normal fetches MUST NOT starve!\n"
      "  const [n1, p1, e404, redir] = await Promise.all([\n"
      "    fetch('" + server.url("/normal") + "').then(r => r.json()),\n"
      "    fetch('" + server.url("/post") + "', { method: 'POST', headers: { 'X-Token': 'abc' }, body: 'payload' }).then(async r => r.status + ':' + (await r.text())),\n"
      "    fetch('" + server.url("/missing") + "').then(async r => r.ok + ':' + r.status + ':' + r.statusText + ':' + (await r.text())),\n"
      "    fetch('" + server.url("/redir") + "').then(async r => r.status + ':' + (await r.json()).fast),\n"
      "  ]);\n"
      "  out.set('NORMAL_OK:' + n1.fast + '|' + p1 + '|' + e404 + '|' + redir);\n"
      "  // Now finish all 6 SSE streams!\n"
      "  let finished = 0;\n"
      "  await Promise.all(readers.map(async (rd) => {\n"
      "    const c2 = await rd.read();\n"
      "    const end = await rd.read();\n"
      "    if (!c2.done && dec.decode(c2.value).startsWith('done:') && end.done) finished++;\n"
      "  }));\n"
      "  out.set('STREAMS_DONE:' + finished);\n"
      "})();\n"
      "mount(() => { const t = element('text'); insert(t, () => out()); return t; });\n";

  {
    Engine engine(std::move(cfg));
    engine.load_module(script, "non_starve.js");

    bool normal_ok = obs.wait_for_contains(
        "NORMAL_OK:true|201:echo:payload|false:404:Not Found:nope|200:true",
        std::chrono::milliseconds(3000));
    if (!normal_ok) release_streams.open();
    REQUIRE_MESSAGE(normal_ok, "normal fetches starved or wrong output: " << obs.latest());
    CHECK(streams_opened.load() == kStreams);

    release_streams.open();
    REQUIRE_MESSAGE(obs.wait_for_contains("STREAMS_DONE:6", std::chrono::milliseconds(3000)),
                    "got: " << obs.latest());
    CHECK(obs.errors().empty());
    engine.stop();
  }
  server.stop();

  {
    std::lock_guard lock(post_mu);
    CHECK(got_post_method == "POST");
    CHECK(got_post_header == "abc");
    CHECK(got_post_body == "payload");
  }
}

TEST_CASE("Streaming fetch (Engine): hot reload & abrupt Engine::stop cancel active SSE streams cleanly") {
  std::atomic<int> v1_closed{0};
  std::atomic<int> v2_active{0};
  std::atomic<int> v2_closed{0};
  Gate v1_ready;
  Gate v2_ready;

  LoopbackHttpServer server([&](const LoopbackHttpServer::Request& req,
                                LoopbackHttpServer::Connection& conn) {
    if (req.path.starts_with("/v1/")) {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("data: v1\n\n"));
      if (conn.wait_until_closed(std::chrono::milliseconds(3000))) {
        v1_closed.fetch_add(1, std::memory_order_relaxed);
      }
    } else if (req.path.starts_with("/v2/sse")) {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("data: v2\n\n"));
      if (v2_active.fetch_add(1, std::memory_order_relaxed) + 1 >= 2) {
        v2_ready.open();
      }
      if (conn.wait_until_closed(std::chrono::milliseconds(3000))) {
        v2_closed.fetch_add(1, std::memory_order_relaxed);
      }
    } else if (req.path == "/v2/hang") {
      if (v2_active.fetch_add(1, std::memory_order_relaxed) + 1 >= 2) {
        v2_ready.open();
      }
      if (conn.wait_until_closed(std::chrono::milliseconds(3000))) {
        v2_closed.fetch_add(1, std::memory_order_relaxed);
      }
    }
  });

  EngineTextObserver obs;
  Engine::Config cfg;
  cfg.on_mount = obs.mount_sink();
  cfg.on_error = obs.error_sink();

  std::string script_v1 =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, insert } from 'cppsh:rt';\n"
      "const out = signal('v1:init');\n"
      "let opened = 0;\n"
      "for (const id of ['a', 'b']) {\n"
      "  (async () => {\n"
      "    const r = await fetch('" + server.url("/v1/") + "' + id);\n"
      "    const rd = r.body.getReader();\n"
      "    await rd.read();\n"
      "    opened++;\n"
      "    out.set('V1_OPEN:' + opened);\n"
      "    await rd.read(); // stays pending across reload\n"
      "  })();\n"
      "}\n"
      "mount(() => { const t = element('text'); insert(t, () => out()); return t; });\n";

  std::string script_v2 =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, insert } from 'cppsh:rt';\n"
      "const out = signal('v2:init');\n"
      "(async () => {\n"
      "  const r = await fetch('" + server.url("/v2/sse") + "');\n"
      "  const rd = r.body.getReader();\n"
      "  await rd.read();\n"
      "  out.set('V2_STREAMING');\n"
      "  await rd.read(); // stays pending across Engine::stop\n"
      "})();\n"
      "fetch('" + server.url("/v2/hang") + "').catch(() => {});\n"
      "mount(() => { const t = element('text'); insert(t, () => out()); return t; });\n";

  {
    Engine engine(std::move(cfg));
    engine.load_module(script_v1, "v1.js");
    REQUIRE_MESSAGE(obs.wait_for_contains("V1_OPEN:2", std::chrono::milliseconds(2000)),
                    "got: " << obs.latest());

    // Hot reload while both v1 SSE streams are open -> must promptly cancel both v1 sockets!
    engine.reload_module(script_v2, "v2.js");
    REQUIRE_MESSAGE(obs.wait_for_contains("V2_STREAMING", std::chrono::milliseconds(2000)),
                    "got: " << obs.latest());
    REQUIRE(v2_ready.wait(std::chrono::milliseconds(2000)));

    // Wait briefly for server threads to observe v1 socket EOFs
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (v1_closed.load() < 2 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(v1_closed.load() == 2);

    // Abrupt Engine::stop() with active SSE stream + pre-header hung fetch -> must finish fast!
    auto t0 = std::chrono::steady_clock::now();
    engine.stop();
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    CHECK(elapsed_ms < 1000);
    CHECK(obs.errors().empty());
  }
  {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (v2_closed.load() < 2 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  server.stop();

  CHECK(v2_closed.load() == 2);
}

TEST_CASE("Streaming fetch (Engine): abort during .text() body buffering, network error & dual-Engine isolation") {
  std::atomic<bool> text_closed{false};
  Gate text_started;

  LoopbackHttpServer server([&](const LoopbackHttpServer::Request& req,
                                LoopbackHttpServer::Connection& conn) {
    if (req.path == "/slow-text") {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/plain\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("partial-body-"));
      text_started.open();
      text_closed.store(conn.wait_until_closed(std::chrono::milliseconds(3000)));
    } else if (req.path.starts_with("/who/")) {
      std::string body = "reply:" + req.path.substr(5);
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Length: " + std::to_string(body.size()) + "\r\n"
          "\r\n" + body);
    }
  });

  // 1. Abort while awaiting res.text() mid-body + network failure
  {
    EngineTextObserver obs;
    Engine::Config cfg;
    cfg.on_mount = obs.mount_sink();
    cfg.on_error = obs.error_sink();

    std::string script =
        "import { mount, signal } from 'cppsh';\n"
        "import { element, insert } from 'cppsh:rt';\n"
        "const out = signal('init');\n"
        "(async () => {\n"
        "  const ac = new AbortController();\n"
        "  const res = await fetch('" + server.url("/slow-text") + "', { signal: ac.signal });\n"
        "  setTimeout(() => ac.abort('text-aborted'), 40);\n"
        "  let r1 = 'bad';\n"
        "  try {\n"
        "    await res.text();\n"
        "  } catch (e) {\n"
        "    r1 = String(e);\n"
        "  }\n"
        "  let r2 = 'bad';\n"
        "  try {\n"
        "    await fetch('http://127.0.0.1:1/unreachable');\n"
        "  } catch (e) {\n"
        "    r2 = e instanceof Error ? 'err' : 'other';\n"
        "  }\n"
        "  out.set(r1 + '|' + r2);\n"
        "})();\n"
        "mount(() => { const t = element('text'); insert(t, () => out()); return t; });\n";

    Engine engine(std::move(cfg));
    engine.load_module(script, "text_abort.js");
    REQUIRE(text_started.wait(std::chrono::milliseconds(2000)));
    REQUIRE_MESSAGE(obs.wait_for_contains("text-aborted|err", std::chrono::milliseconds(3000)),
                    "got: " << obs.latest());
    CHECK(obs.errors().empty());
    engine.stop();
  }

  // 2. Two independent Engine instances running concurrent fetches with zero shared state
  {
    EngineTextObserver obsA, obsB;
    Engine::Config cfgA, cfgB;
    cfgA.on_mount = obsA.mount_sink();
    cfgA.on_error = obsA.error_sink();
    cfgB.on_mount = obsB.mount_sink();
    cfgB.on_error = obsB.error_sink();

    auto make_script = [&](const std::string& tag) {
      return "import { mount, signal } from 'cppsh';\n"
             "import { element, insert } from 'cppsh:rt';\n"
             "const out = signal('init');\n"
             "fetch('" + server.url("/who/" + tag) + "').then(r => r.text()).then(t => out.set(t));\n"
             "mount(() => { const t = element('text'); insert(t, () => out()); return t; });\n";
    };

    Engine engA(std::move(cfgA));
    Engine engB(std::move(cfgB));
    engA.load_module(make_script("engA"), "a.js");
    engB.load_module(make_script("engB"), "b.js");

    REQUIRE(obsA.wait_for_contains("reply:engA", std::chrono::milliseconds(2000)));
    REQUIRE(obsB.wait_for_contains("reply:engB", std::chrono::milliseconds(2000)));
    CHECK(obsA.errors().empty());
    CHECK(obsB.errors().empty());
    engA.stop();
    engB.stop();
  }

  {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (!text_closed.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  server.stop();
  CHECK(text_closed.load());
}

TEST_CASE("Streaming fetch: for-await releases res.body.locked upon normal EOF (sync & async)") {
  Gate send_second;
  LoopbackHttpServer server([&](const LoopbackHttpServer::Request& req,
                                LoopbackHttpServer::Connection& conn) {
    if (req.path == "/stream") {
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/plain\r\n"
          "Transfer-Encoding: chunked\r\n"
          "\r\n");
      conn.send_all(make_chunked("part1-"));
      if (!send_second.wait(std::chrono::milliseconds(3000))) return;
      conn.send_all(make_chunked("part2"));
      conn.send_all("0\r\n\r\n");
    } else {
      std::string body = "buffered";
      conn.send_all(
          "HTTP/1.1 200 OK\r\n"
          "Content-Length: " + std::to_string(body.size()) + "\r\n"
          "\r\n" + body);
    }
  });

  EngineTextObserver obs;
  Engine::Config cfg;
  cfg.on_mount = obs.mount_sink();
  cfg.on_error = obs.error_sink();

  std::string script =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, insert } from 'cppsh:rt';\n"
      "const out = signal('init');\n"
      "(async () => {\n"
      "  const dec = new TextDecoder();\n"
      "  // 1. Streaming EOF (pending read resolved on close)\n"
      "  const r1 = await fetch('" + server.url("/stream") + "');\n"
      "  const lockBefore1 = r1.body.locked;\n"
      "  let lockDuring1 = false;\n"
      "  let txt1 = '';\n"
      "  for await (const ch of r1.body) {\n"
      "    if (r1.body.locked) lockDuring1 = true;\n"
      "    txt1 += dec.decode(ch, { stream: true });\n"
      "    out.set('MID:' + txt1);\n"
      "  }\n"
      "  const lockAfter1 = r1.body.locked;\n"
      "  // 2. Buffered EOF (stream already closed before final next())\n"
      "  const r2 = await fetch('" + server.url("/fast") + "');\n"
      "  await new Promise((res) => setTimeout(res, 20));\n"
      "  let txt2 = '';\n"
      "  for await (const ch of r2.body) {\n"
      "    txt2 += dec.decode(ch);\n"
      "  }\n"
      "  const lockAfter2 = r2.body.locked;\n"
      "  out.set(`OK:${lockBefore1},${lockDuring1},${lockAfter1},${txt1}|${lockAfter2},${txt2}`);\n"
      "})();\n"
      "mount(() => { const t = element('text'); insert(t, () => out()); return t; });\n";

  {
    Engine engine(std::move(cfg));
    engine.load_module(script, "for_await_unlock.js");
    bool got_mid = obs.wait_for_contains("MID:part1-", std::chrono::milliseconds(2000));
    send_second.open();
    REQUIRE_MESSAGE(got_mid, "got: " << obs.latest());
    REQUIRE_MESSAGE(
        obs.wait_for_contains("OK:false,true,false,part1-part2|false,buffered",
                              std::chrono::milliseconds(3000)),
        "got: " << obs.latest());
    CHECK(obs.errors().empty());
    engine.stop();
  }
  server.stop();
}
