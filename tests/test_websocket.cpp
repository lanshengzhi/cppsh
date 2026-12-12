#include "cppsh/engine/engine.hpp"

#include <doctest/doctest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace cppsh;

namespace {

// Minimal RFC 3174 SHA-1 for RFC 6455 Sec-WebSocket-Accept in loopback tests.
std::array<uint8_t, 20> sha1_bytes(std::string_view input) {
  auto rotl = [](uint32_t v, unsigned int b) -> uint32_t { return (v << b) | (v >> (32 - b)); };

  uint64_t bit_len = static_cast<uint64_t>(input.size()) * 8u;
  std::vector<uint8_t> msg(input.begin(), input.end());
  msg.push_back(0x80u);
  while ((msg.size() % 64u) != 56u) msg.push_back(0x00u);
  for (int i = 7; i >= 0; --i) {
    msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));
  }

  uint32_t h0 = 0x67452301u;
  uint32_t h1 = 0xEFCDAB89u;
  uint32_t h2 = 0x98BADCFEu;
  uint32_t h3 = 0x10325476u;
  uint32_t h4 = 0xC3D2E1F0u;

  for (size_t off = 0; off < msg.size(); off += 64u) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(msg[off + i * 4]) << 24) |
             (static_cast<uint32_t>(msg[off + i * 4 + 1]) << 16) |
             (static_cast<uint32_t>(msg[off + i * 4 + 2]) << 8) |
             static_cast<uint32_t>(msg[off + i * 4 + 3]);
    }
    for (int i = 16; i < 80; ++i) {
      w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; ++i) {
      uint32_t f = 0, k = 0;
      if (i < 20) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999u;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1u;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCu;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6u;
      }
      uint32_t temp = rotl(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = rotl(b, 30);
      b = a;
      a = temp;
    }
    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
  }

  std::array<uint8_t, 20> digest{};
  uint32_t hs[5] = {h0, h1, h2, h3, h4};
  for (int i = 0; i < 5; ++i) {
    digest[i * 4] = static_cast<uint8_t>((hs[i] >> 24) & 0xFFu);
    digest[i * 4 + 1] = static_cast<uint8_t>((hs[i] >> 16) & 0xFFu);
    digest[i * 4 + 2] = static_cast<uint8_t>((hs[i] >> 8) & 0xFFu);
    digest[i * 4 + 3] = static_cast<uint8_t>(hs[i] & 0xFFu);
  }
  return digest;
}

std::string base64_encode(const uint8_t* data, size_t len) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    uint32_t n = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < len) n |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < len) n |= static_cast<uint32_t>(data[i + 2]);
    out.push_back(kTable[(n >> 18) & 0x3Fu]);
    out.push_back(kTable[(n >> 12) & 0x3Fu]);
    out.push_back(i + 1 < len ? kTable[(n >> 6) & 0x3Fu] : '=');
    out.push_back(i + 2 < len ? kTable[n & 0x3Fu] : '=');
  }
  return out;
}

// Local loopback RFC 6455 WebSocket server supporting TCP (AF_INET) and Unix Domain Socket (AF_UNIX).
class LoopbackWsServer {
 public:
  enum class Mode { Echo, StallHandshake, RejectHttp };

  explicit LoopbackWsServer(Mode mode = Mode::Echo, std::string unix_path = {})
      : mode_(mode), unix_path_(std::move(unix_path)) {
    if (!unix_path_.empty()) {
      ::unlink(unix_path_.c_str());
      listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
      REQUIRE(listen_fd_ >= 0);
      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      REQUIRE(unix_path_.size() < sizeof(addr.sun_path));
      std::strncpy(addr.sun_path, unix_path_.c_str(), sizeof(addr.sun_path) - 1);
      REQUIRE(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
      REQUIRE(::listen(listen_fd_, 16) == 0);
    } else {
      listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
      REQUIRE(listen_fd_ >= 0);
      int opt = 1;
      ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      addr.sin_port = 0;
      REQUIRE(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
      socklen_t len = sizeof(addr);
      REQUIRE(::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
      port_ = ntohs(addr.sin_port);
      REQUIRE(::listen(listen_fd_, 16) == 0);
    }

    accept_thread_ = std::thread([this]() { accept_loop(); });
  }

  ~LoopbackWsServer() { stop(); }

  void stop() {
    if (stop_.exchange(true)) return;
    if (listen_fd_ >= 0) {
      ::shutdown(listen_fd_, SHUT_RDWR);
      ::close(listen_fd_);
      listen_fd_ = -1;
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    std::vector<std::thread> workers;
    {
      std::lock_guard lock(mu_);
      workers.swap(client_threads_);
    }
    for (auto& t : workers) {
      if (t.joinable()) t.join();
    }
    if (!unix_path_.empty()) {
      ::unlink(unix_path_.c_str());
    }
  }

  uint16_t port() const noexcept { return port_; }
  const std::string& unix_path() const noexcept { return unix_path_; }

  std::string last_request_path() {
    std::lock_guard lock(mu_);
    return last_path_;
  }
  std::string last_header(const std::string& lower_key) {
    std::lock_guard lock(mu_);
    auto it = last_headers_.find(lower_key);
    return it != last_headers_.end() ? it->second : "";
  }
  int accepted_count() const noexcept { return accepted_count_.load(); }

 private:
  bool read_exact(int fd, uint8_t* dst, size_t n) {
    size_t got = 0;
    while (got < n && !stop_.load()) {
      pollfd pfd{fd, POLLIN, 0};
      int pr = ::poll(&pfd, 1, 50);
      if (pr < 0) return false;
      if (pr == 0) continue;
      ssize_t r = ::recv(fd, dst + got, n - got, 0);
      if (r <= 0) return false;
      got += static_cast<size_t>(r);
    }
    return got == n;
  }

  bool write_all(int fd, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < n && !stop_.load()) {
      ssize_t w = ::send(fd, p + sent, n - sent, MSG_NOSIGNAL);
      if (w <= 0) return false;
      sent += static_cast<size_t>(w);
    }
    return sent == n;
  }

  bool send_frame(int fd, bool fin, uint8_t opcode, const uint8_t* payload, size_t len) {
    std::vector<uint8_t> hdr;
    hdr.push_back(static_cast<uint8_t>((fin ? 0x80u : 0x00u) | (opcode & 0x0Fu)));
    if (len < 126) {
      hdr.push_back(static_cast<uint8_t>(len));
    } else if (len <= 0xFFFFu) {
      hdr.push_back(126);
      hdr.push_back(static_cast<uint8_t>((len >> 8) & 0xFFu));
      hdr.push_back(static_cast<uint8_t>(len & 0xFFu));
    } else {
      hdr.push_back(127);
      for (int i = 7; i >= 0; --i) {
        hdr.push_back(static_cast<uint8_t>((static_cast<uint64_t>(len) >> (i * 8)) & 0xFFu));
      }
    }
    if (!write_all(fd, hdr.data(), hdr.size())) return false;
    if (len > 0 && !write_all(fd, payload, len)) return false;
    return true;
  }

  void accept_loop() {
    while (!stop_.load()) {
      pollfd pfd{listen_fd_, POLLIN, 0};
      int pr = ::poll(&pfd, 1, 50);
      if (pr <= 0) continue;
      int cfd = ::accept(listen_fd_, nullptr, nullptr);
      if (cfd < 0) continue;
      accepted_count_.fetch_add(1);
      std::lock_guard lock(mu_);
      client_threads_.emplace_back([this, cfd]() { handle_client(cfd); });
    }
  }

  void handle_client(int fd) {
    struct FdGuard {
      int fd;
      ~FdGuard() {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
      }
    } guard{fd};

    // Read HTTP Upgrade request headers
    std::string req;
    char ch = 0;
    while (!stop_.load() && req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
      pollfd pfd{fd, POLLIN, 0};
      int pr = ::poll(&pfd, 1, 50);
      if (pr < 0) return;
      if (pr == 0) continue;
      ssize_t r = ::recv(fd, &ch, 1, 0);
      if (r <= 0) return;
      req.push_back(ch);
      // Non-HTTP binary data (e.g., TLS ClientHello 0x16 from wss://): break immediately in RejectHttp mode.
      if (mode_ == Mode::RejectHttp && req.size() == 1 && static_cast<unsigned char>(ch) == 0x16u) {
        break;
      }
    }
    if (stop_.load()) return;

    if (mode_ == Mode::StallHandshake) {
      while (!stop_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      return;
    }

    if (mode_ == Mode::RejectHttp) {
      const std::string resp = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n";
      write_all(fd, resp.data(), resp.size());
      return;
    }

    // Parse request line + headers
    std::string req_path;
    std::unordered_map<std::string, std::string> hdrs;
    size_t pos = 0;
    bool first_line = true;
    while (pos < req.size()) {
      auto eol = req.find("\r\n", pos);
      if (eol == std::string::npos || eol == pos) break;
      std::string line = req.substr(pos, eol - pos);
      pos = eol + 2;
      if (first_line) {
        first_line = false;
        auto sp1 = line.find(' ');
        auto sp2 = (sp1 != std::string::npos) ? line.find(' ', sp1 + 1) : std::string::npos;
        if (sp1 != std::string::npos && sp2 != std::string::npos) {
          req_path = line.substr(sp1 + 1, sp2 - sp1 - 1);
        }
      } else if (auto colon = line.find(':'); colon != std::string::npos) {
        std::string k = line.substr(0, colon);
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c) {
          return static_cast<char>(std::tolower(c));
        });
        std::string v = line.substr(colon + 1);
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
        hdrs[std::move(k)] = std::move(v);
      }
    }

    {
      std::lock_guard lock(mu_);
      last_path_ = req_path;
      last_headers_ = hdrs;
    }

    auto key_it = hdrs.find("sec-websocket-key");
    if (key_it == hdrs.end()) return;
    auto digest = sha1_bytes(key_it->second + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    std::string accept = base64_encode(digest.data(), digest.size());

    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " +
        accept + "\r\n";
    if (auto pit = hdrs.find("sec-websocket-protocol"); pit != hdrs.end() && !pit->second.empty()) {
      std::string first_proto = pit->second;
      if (auto comma = first_proto.find(','); comma != std::string::npos) {
        first_proto = first_proto.substr(0, comma);
      }
      while (!first_proto.empty() && first_proto.back() == ' ') first_proto.pop_back();
      resp += "Sec-WebSocket-Protocol: " + first_proto + "\r\n";
    }
    resp += "\r\n";
    if (!write_all(fd, resp.data(), resp.size())) return;

    // Frame echo loop
    std::vector<uint8_t> frag_buf;
    uint8_t frag_opcode = 0;
    while (!stop_.load()) {
      uint8_t b[2];
      if (!read_exact(fd, b, 2)) break;
      bool fin = (b[0] & 0x80u) != 0;
      uint8_t opcode = b[0] & 0x0Fu;
      bool masked = (b[1] & 0x80u) != 0;
      uint64_t plen = b[1] & 0x7Fu;
      if (plen == 126) {
        uint8_t ext[2];
        if (!read_exact(fd, ext, 2)) break;
        plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
      } else if (plen == 127) {
        uint8_t ext[8];
        if (!read_exact(fd, ext, 8)) break;
        plen = 0;
        for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
      }
      uint8_t mask[4] = {0, 0, 0, 0};
      if (masked && !read_exact(fd, mask, 4)) break;
      std::vector<uint8_t> payload(static_cast<size_t>(plen));
      if (plen > 0 && !read_exact(fd, payload.data(), payload.size())) break;
      if (masked) {
        for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i & 3u];
      }

      if (opcode == 0x8) {
        // Close frame: echo back and close
        send_frame(fd, true, 0x8, payload.data(), payload.size());
        break;
      }
      if (opcode == 0x9) {
        // Ping -> Pong
        send_frame(fd, true, 0xA, payload.data(), payload.size());
        continue;
      }
      if (opcode == 0xA) {
        // Pong
        continue;
      }

      if (opcode != 0x0) {
        frag_opcode = opcode;
        frag_buf = std::move(payload);
      } else {
        frag_buf.insert(frag_buf.end(), payload.begin(), payload.end());
      }
      if (!fin) continue;

      if (frag_opcode == 0x1) {
        std::string text(frag_buf.begin(), frag_buf.end());
        if (text == "__FRAGMENTED__") {
          const std::string p1 = "frag-1|";
          const std::string p2 = "frag-2|";
          const std::string p3 = "frag-3";
          const std::string ping = "hb";
          if (!send_frame(fd, false, 0x1, reinterpret_cast<const uint8_t*>(p1.data()), p1.size())) break;
          if (!send_frame(fd, true, 0x9, reinterpret_cast<const uint8_t*>(ping.data()), ping.size())) break;
          if (!send_frame(fd, false, 0x0, reinterpret_cast<const uint8_t*>(p2.data()), p2.size())) break;
          if (!send_frame(fd, true, 0x0, reinterpret_cast<const uint8_t*>(p3.data()), p3.size())) break;
          continue;
        }
        if (text == "__REMOTE_CLOSE__") {
          std::vector<uint8_t> close_payload;
          uint16_t code = 4001;
          close_payload.push_back(static_cast<uint8_t>((code >> 8) & 0xFFu));
          close_payload.push_back(static_cast<uint8_t>(code & 0xFFu));
          const std::string reason = "server-shutdown";
          close_payload.insert(close_payload.end(), reason.begin(), reason.end());
          send_frame(fd, true, 0x8, close_payload.data(), close_payload.size());
          // Wait briefly for client close echo
          uint8_t dummy[2];
          read_exact(fd, dummy, 2);
          break;
        }
      }

      if (!send_frame(fd, true, frag_opcode, frag_buf.data(), frag_buf.size())) break;
    }
  }

  Mode mode_;
  std::string unix_path_;
  int listen_fd_ = -1;
  uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> accepted_count_{0};
  std::thread accept_thread_;
  std::mutex mu_;
  std::vector<std::thread> client_threads_;
  std::string last_path_;
  std::unordered_map<std::string, std::string> last_headers_;
};

}  // namespace

TEST_CASE("HeadlessEngine: WebSocket JS API contract (states, text/binary frames, UDS options, listeners, validation)") {
  struct RecordedWsOps {
    struct ConnectCall {
      uint64_t ws_id = 0;
      WsConnectRequest req;
    };
    struct SendCall {
      uint64_t ws_id = 0;
      WsFrame frame;
    };
    struct CloseCall {
      uint64_t ws_id = 0;
      uint16_t code = 0;
      std::string reason;
    };
    std::vector<ConnectCall> connects;
    std::vector<SendCall> sends;
    std::vector<CloseCall> closes;
  };

  RecordedWsOps recorded;

  HeadlessEngine::Options opts;
  opts.ws_transport.connect = [&](uint64_t ws_id, WsConnectRequest req) {
    recorded.connects.push_back({ws_id, std::move(req)});
  };
  opts.ws_transport.send = [&](uint64_t ws_id, WsFrame frame) {
    recorded.sends.push_back({ws_id, std::move(frame)});
  };
  opts.ws_transport.close = [&](uint64_t ws_id, uint16_t code, std::string reason) {
    recorded.closes.push_back({ws_id, code, std::move(reason)});
  };

  constexpr const char* kWsContractBundle = R"js(
import { mount, signal } from "cppsh";
import { element, append, insert } from "cppsh:rt";

const log = signal("");
const appendLog = (s) => log.update((prev) => (prev ? prev + "|" + s : s));

// 1. Constants & URL validation
appendLog(`consts:${WebSocket.CONNECTING},${WebSocket.OPEN},${WebSocket.CLOSING},${WebSocket.CLOSED}`);

let badUrlThrew = false;
try {
  new WebSocket("http://example.com");
} catch (e) {
  badUrlThrew = true;
}
appendLog(`badUrl:${badUrlThrew}`);

// 2. Primary WebSocket with protocols + custom headers + UDS option
const ws = new WebSocket("ws://127.0.0.1:9000/stream", ["ade.v1", "json"], {
  headers: { Authorization: "Bearer tok" },
});
appendLog(`init:${ws.readyState},${ws.binaryType},${ws.url}`);

// Sending while CONNECTING must throw
let earlySendThrew = false;
try {
  ws.send("too-early");
} catch (e) {
  earlySendThrew = true;
}
appendLog(`earlySend:${earlySendThrew}`);

// Invalid close code / overly long reason must throw
let badCodeThrew = false;
try {
  ws.close(1002);
} catch (e) {
  badCodeThrew = true;
}
let badReasonThrew = false;
try {
  ws.close(1000, "x".repeat(124));
} catch (e) {
  badReasonThrew = true;
}
appendLog(`badClose:${badCodeThrew},${badReasonThrew}`);

const extraListener = (ev) => appendLog(`listener:${ev.type}`);
ws.addEventListener("open", extraListener);

ws.onopen = () => {
  appendLog(`open:${ws.readyState},${ws.protocol}`);
  ws.send("hello UTF-8 🚀");
  const ab = new Uint8Array([10, 20, 30, 40]).buffer;
  ws.send(ab);
  // Subarray view with non-zero byteOffset!
  const backing = new Uint8Array([99, 1, 2, 3, 88]);
  ws.send(backing.subarray(1, 4));
};

let msgCount = 0;
ws.onmessage = (ev) => {
  msgCount++;
  if (typeof ev.data === "string") {
    appendLog(`msg-txt:${ev.data}`);
  } else if (ev.data instanceof ArrayBuffer) {
    const u8 = new Uint8Array(ev.data);
    appendLog(`msg-ab:${Array.from(u8).join(",")}`);
    ws.binaryType = "uint8array";
  } else if (ev.data instanceof Uint8Array) {
    appendLog(`msg-u8:${Array.from(ev.data).join(",")}`);
    ws.close(1000, "bye");
    appendLog(`closing:${ws.readyState}`);
  }
};

ws.onerror = (ev) => {
  appendLog(`err:${ev.message}`);
};

ws.onclose = (ev) => {
  appendLog(`close:${ws.readyState},${ev.code},${ev.reason},${ev.wasClean}`);
};

// 3. Unix Domain Socket shorthand ws+unix:// and explicit unixSocketPath
const wsUnix1 = new WebSocket("ws+unix:///tmp/test-ade.sock:/v1/ws");
const wsUnix2 = new WebSocket("ws://localhost/v2/ws", { unixSocketPath: "/tmp/test-ade2.sock" });
// Keep references scoped; wsUnix1/wsUnix2 intentionally stay open to verify clean shutdown GC!
void wsUnix1;
void wsUnix2;

mount(() => {
  const root = element("view");
  const txt = element("text");
  insert(txt, () => log());
  append(root, txt);
  return root;
});
)js";

  HeadlessEngine engine(std::move(opts));
  auto init = engine.load_module(kWsContractBundle, "ws_contract.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  REQUIRE(recorded.connects.size() == 3);
  const uint64_t ws1_id = recorded.connects[0].ws_id;
  CHECK(recorded.connects[0].req.url == "ws://127.0.0.1:9000/stream");
  CHECK(recorded.connects[0].req.unix_socket_path.empty());
  CHECK(recorded.connects[0].req.protocols == std::vector<std::string>{"ade.v1", "json"});
  CHECK(recorded.connects[0].req.headers.at("Authorization") == "Bearer tok");

  CHECK(recorded.connects[1].req.url == "ws://localhost/v1/ws");
  CHECK(recorded.connects[1].req.unix_socket_path == "/tmp/test-ade.sock");

  CHECK(recorded.connects[2].req.url == "ws://localhost/v2/ws");
  CHECK(recorded.connects[2].req.unix_socket_path == "/tmp/test-ade2.sock");

  // Simulate Open
  WsEvent open_ev;
  open_ev.kind = WsEvent::Kind::Open;
  open_ev.ws_id = ws1_id;
  open_ev.protocol = "ade.v1";
  auto t_open = engine.dispatch_ws_event(open_ev);
  REQUIRE_MESSAGE(t_open.js.ok, t_open.js.error);

  REQUIRE(recorded.sends.size() == 3);
  CHECK_FALSE(recorded.sends[0].frame.is_binary);
  CHECK(std::string(recorded.sends[0].frame.data.begin(), recorded.sends[0].frame.data.end()) ==
        "hello UTF-8 🚀");
  CHECK(recorded.sends[1].frame.is_binary);
  CHECK(recorded.sends[1].frame.data == std::vector<uint8_t>{10, 20, 30, 40});
  CHECK(recorded.sends[2].frame.is_binary);
  CHECK(recorded.sends[2].frame.data == std::vector<uint8_t>{1, 2, 3});

  // Simulate incoming text message
  WsEvent txt_ev;
  txt_ev.kind = WsEvent::Kind::Message;
  txt_ev.ws_id = ws1_id;
  txt_ev.is_binary = false;
  const std::string reply = "pong-utf8";
  txt_ev.payload.assign(reply.begin(), reply.end());
  REQUIRE(engine.dispatch_ws_event(txt_ev).js.ok);

  // Simulate incoming binary message (binaryType == "arraybuffer")
  WsEvent bin1_ev;
  bin1_ev.kind = WsEvent::Kind::Message;
  bin1_ev.ws_id = ws1_id;
  bin1_ev.is_binary = true;
  bin1_ev.payload = {7, 8, 9};
  REQUIRE(engine.dispatch_ws_event(bin1_ev).js.ok);

  // Simulate incoming binary message (binaryType switched to "uint8array")
  WsEvent bin2_ev;
  bin2_ev.kind = WsEvent::Kind::Message;
  bin2_ev.ws_id = ws1_id;
  bin2_ev.is_binary = true;
  bin2_ev.payload = {42, 43};
  REQUIRE(engine.dispatch_ws_event(bin2_ev).js.ok);

  REQUIRE(recorded.closes.size() == 1);
  CHECK(recorded.closes[0].ws_id == ws1_id);
  CHECK(recorded.closes[0].code == 1000);
  CHECK(recorded.closes[0].reason == "bye");

  // Simulate Error + Close
  WsEvent err_ev;
  err_ev.kind = WsEvent::Kind::Error;
  err_ev.ws_id = ws1_id;
  err_ev.error = "simulated error";
  REQUIRE(engine.dispatch_ws_event(err_ev).js.ok);

  WsEvent close_ev;
  close_ev.kind = WsEvent::Kind::Close;
  close_ev.ws_id = ws1_id;
  close_ev.close_code = 1000;
  close_ev.close_reason = "bye";
  close_ev.was_clean = true;
  auto t_close = engine.dispatch_ws_event(close_ev);
  REQUIRE_MESSAGE(t_close.js.ok, t_close.js.error);

  std::string final_text;
  for (const auto& item : t_close.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout) final_text = tl->layout->content.plain_text();
    }
  }
  CHECK(final_text ==
        "consts:0,1,2,3"
        "|badUrl:true"
        "|init:0,arraybuffer,ws://127.0.0.1:9000/stream"
        "|earlySend:true"
        "|badClose:true,true"
        "|open:1,ade.v1"
        "|listener:open"
        "|msg-txt:pong-utf8"
        "|msg-ab:7,8,9"
        "|msg-u8:42,43"
        "|closing:2"
        "|err:simulated error"
        "|close:3,1000,bye,true");
}

TEST_CASE("Engine: dual-thread WebSocket over TCP loopback (text/binary echo, fragmentation, remote & client close)") {
  LoopbackWsServer server(LoopbackWsServer::Mode::Echo);

  std::mutex mu;
  std::condition_variable cv;
  std::string latest_text;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.initial_viewport = Size{400.0f, 300.0f};
  cfg.on_mount = [&](MountBatch batch) {
    {
      std::lock_guard lock(mu);
      for (const auto& item : batch.items) {
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout) latest_text = tl->layout->content.plain_text();
        }
      }
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    {
      std::lock_guard lock(mu);
      errors.push_back(std::move(err));
    }
    cv.notify_all();
  };

  auto wait_for_substr = [&](std::string_view needle) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, std::chrono::seconds(5), [&]() {
      return latest_text.find(needle) != std::string::npos || !errors.empty();
    });
  };

  // Test 1: Text echo, ArrayBuffer binary echo, large 96 KiB Uint8Array binary echo,
  // fragmented message + interleaved PING reassembly, and client close(1000, "done").
  const std::string bundle1 =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, append, insert } from 'cppsh:rt';\n"
      "const status = signal('connecting');\n"
      "const events = [];\n"
      "const push = (s) => { events.push(s); status.set(events.join('|')); };\n"
      "const ws = new WebSocket('ws://127.0.0.1:" + std::to_string(server.port()) +
      "/echo', ['ade.v1', 'json'], { headers: { 'X-ADE-Client': 'cppsh-test' } });\n"
      "let step = 0;\n"
      "ws.onopen = () => {\n"
      "  push('open:' + ws.protocol);\n"
      "  ws.send('hello-utf8-你好');\n"
      "};\n"
      "ws.onmessage = (ev) => {\n"
      "  step++;\n"
      "  if (step === 1) {\n"
      "    push('txt:' + ev.data);\n"
      "    ws.send(new Uint8Array([1, 2, 3, 250, 255]).buffer);\n"
      "  } else if (step === 2) {\n"
      "    const u = new Uint8Array(ev.data);\n"
      "    push('bin1:' + (ev.data instanceof ArrayBuffer) + ':' + Array.from(u).join(','));\n"
      "    ws.binaryType = 'uint8array';\n"
      "    const big = new Uint8Array(96 * 1024);\n"
      "    for (let i = 0; i < big.length; i++) big[i] = (i * 31) & 0xff;\n"
      "    ws.send(big);\n"
      "  } else if (step === 3) {\n"
      "    const ok = (ev.data instanceof Uint8Array) && ev.data.length === 96 * 1024 &&\n"
      "               ev.data[0] === 0 && ev.data[1234] === ((1234 * 31) & 0xff) &&\n"
      "               ev.data[96 * 1024 - 1] === (((96 * 1024 - 1) * 31) & 0xff);\n"
      "    push('big:' + ok);\n"
      "    ws.send('__FRAGMENTED__');\n"
      "  } else if (step === 4) {\n"
      "    push('frag:' + ev.data);\n"
      "    ws.close(1000, 'done');\n"
      "  }\n"
      "};\n"
      "ws.onclose = (ev) => {\n"
      "  push('close:' + ev.code + ':' + ev.reason + ':' + ev.wasClean);\n"
      "};\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  const t = element('text');\n"
      "  insert(t, () => status());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  // Test 2: Remote-initiated close with custom code 4001 & reason "server-shutdown".
  const std::string bundle2 =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, append, insert } from 'cppsh:rt';\n"
      "const status = signal('init2');\n"
      "const ws = new WebSocket('ws://127.0.0.1:" + std::to_string(server.port()) + "/remote');\n"
      "ws.onopen = () => ws.send('__REMOTE_CLOSE__');\n"
      "ws.onclose = (ev) => status.set('rclose:' + ws.readyState + ':' + ev.code + ':' + ev.reason + ':' + ev.wasClean);\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  const t = element('text');\n"
      "  insert(t, () => status());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  {
    Engine engine(std::move(cfg));
    engine.load_module(bundle1, "ws_tcp.js");
    REQUIRE(wait_for_substr("close:"));
    CHECK(errors.empty());
    CHECK(latest_text ==
          "open:ade.v1|txt:hello-utf8-你好|bin1:true:1,2,3,250,255|big:true|frag:frag-1|frag-2|frag-3|close:1000:done:true");
    CHECK(server.last_request_path() == "/echo");
    CHECK(server.last_header("x-ade-client") == "cppsh-test");

    engine.reload_module(bundle2, "ws_remote_close.js");
    REQUIRE(wait_for_substr("rclose:"));
    CHECK(errors.empty());
    CHECK(latest_text == "rclose:3:4001:server-shutdown:true");
    engine.stop();
  }
}

TEST_CASE("Engine: dual-thread WebSocket over Unix Domain Socket (options & ws+unix://) and error handling") {
  const std::string sock_path =
      "/tmp/cppsh_ws_uds_" + std::to_string(::getpid()) + ".sock";
  LoopbackWsServer uds_server(LoopbackWsServer::Mode::Echo, sock_path);
  LoopbackWsServer reject_server(LoopbackWsServer::Mode::RejectHttp);

  std::mutex mu;
  std::condition_variable cv;
  std::string latest_text;
  std::vector<std::string> errors;

  auto make_cfg = [&]() {
    Engine::Config cfg;
    cfg.initial_viewport = Size{400.0f, 300.0f};
    cfg.on_mount = [&](MountBatch batch) {
      {
        std::lock_guard lock(mu);
        for (const auto& item : batch.items) {
          if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
            if (tl->layout) latest_text = tl->layout->content.plain_text();
          }
        }
      }
      cv.notify_all();
    };
    cfg.on_error = [&](std::string err) {
      {
        std::lock_guard lock(mu);
        errors.push_back(std::move(err));
      }
      cv.notify_all();
    };
    return cfg;
  };

  auto wait_for = [&](std::string_view needle) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, std::chrono::seconds(5), [&]() {
      return latest_text.find(needle) != std::string::npos || !errors.empty();
    });
  };

  // 1. Both unixSocketPath option and ws+unix:// scheme over real AF_UNIX server
  const std::string uds_bundle =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, append, insert } from 'cppsh:rt';\n"
      "const out = signal('uds-init');\n"
      "const log = [];\n"
      "const add = (s) => { log.push(s); out.set(log.join('|')); };\n"
      "const ws1 = new WebSocket('ws://localhost/ade/rpc', { unixSocketPath: '" + sock_path + "' });\n"
      "ws1.onopen = () => ws1.send('via-opt');\n"
      "ws1.onmessage = (ev) => {\n"
      "  add('opt:' + ev.data);\n"
      "  ws1.close(1000, 'ok');\n"
      "};\n"
      "ws1.onclose = (ev) => {\n"
      "  add('opt-close:' + ev.code + ':' + ev.wasClean);\n"
      "  const ws2 = new WebSocket('ws+unix://" + sock_path + ":/v2/stream');\n"
      "  ws2.onopen = () => ws2.send(new Uint8Array([9, 8, 7]).buffer);\n"
      "  ws2.onmessage = (ev2) => {\n"
      "    add('uri:' + Array.from(new Uint8Array(ev2.data)).join(','));\n"
      "    ws2.close(1000);\n"
      "  };\n"
      "  ws2.onclose = (ev2) => add('uri-done:' + ev2.wasClean);\n"
      "};\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  const t = element('text');\n"
      "  insert(t, () => out());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  // 2. Error handling: HTTP 403 reject + wss:// against non-TLS loopback + missing UDS path
  const std::string err_bundle =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, append, insert } from 'cppsh:rt';\n"
      "const out = signal('err-init');\n"
      "let rejErr = false, rejClosed = false;\n"
      "let wssErr = false, wssClosed = false;\n"
      "let udsErr = false, udsClosed = false;\n"
      "const update = () => {\n"
      "  if (rejClosed && wssClosed && udsClosed) {\n"
      "    out.set(`errs:${rejErr},${wssErr},${udsErr}`);\n"
      "  }\n"
      "};\n"
      "const w1 = new WebSocket('ws://127.0.0.1:" + std::to_string(reject_server.port()) + "/denied');\n"
      "w1.onerror = (e) => { if (e.message.length > 0) rejErr = true; };\n"
      "w1.onclose = (e) => { if (!e.wasClean && w1.readyState === 3) { rejClosed = true; update(); } };\n"
      "const w2 = new WebSocket('wss://127.0.0.1:" + std::to_string(reject_server.port()) + "/tls-fail');\n"
      "w2.onerror = (e) => { if (e.message.length > 0) wssErr = true; };\n"
      "w2.onclose = (e) => { if (!e.wasClean && w2.readyState === 3) { wssClosed = true; update(); } };\n"
      "const w3 = new WebSocket('ws+unix:///tmp/cppsh_nonexistent_ws_socket_99999.sock:/rpc');\n"
      "w3.onerror = (e) => { if (e.message.length > 0) udsErr = true; };\n"
      "w3.onclose = (e) => { if (!e.wasClean && w3.readyState === 3) { udsClosed = true; update(); } };\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  const t = element('text');\n"
      "  insert(t, () => out());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  {
    Engine engine(make_cfg());
    engine.load_module(uds_bundle, "ws_uds.js");
    REQUIRE(wait_for("uri-done:"));
    CHECK(errors.empty());
    CHECK(latest_text == "opt:via-opt|opt-close:1000:true|uri:9,8,7|uri-done:true");
    CHECK(uds_server.last_request_path() == "/v2/stream");

    engine.reload_module(err_bundle, "ws_errors.js");
    REQUIRE(wait_for("errs:"));
    CHECK(errors.empty());
    CHECK(latest_text == "errs:true,true,true");
    engine.stop();
  }
}

TEST_CASE("Engine: abrupt WebSocket cancellation during hot reload and shutdown, plus multi-Engine isolation") {
  LoopbackWsServer echo_server(LoopbackWsServer::Mode::Echo);
  LoopbackWsServer stall_server(LoopbackWsServer::Mode::StallHandshake);

  std::mutex mu;
  std::condition_variable cv;
  std::string text1;
  std::string text2;
  std::vector<std::string> errors;

  auto make_cfg = [&](std::string* sink) {
    Engine::Config cfg;
    cfg.initial_viewport = Size{320.0f, 240.0f};
    cfg.on_mount = [&, sink](MountBatch batch) {
      {
        std::lock_guard lock(mu);
        for (const auto& item : batch.items) {
          if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
            if (tl->layout) *sink = tl->layout->content.plain_text();
          }
        }
      }
      cv.notify_all();
    };
    cfg.on_error = [&](std::string err) {
      {
        std::lock_guard lock(mu);
        errors.push_back(std::move(err));
      }
      cv.notify_all();
    };
    return cfg;
  };

  // Generation 1 opens BOTH a stalled connecting socket AND an active streaming socket.
  const std::string gen1 =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, append, insert } from 'cppsh:rt';\n"
      "const out = signal('gen1-wait');\n"
      "const stalled = new WebSocket('ws://127.0.0.1:" + std::to_string(stall_server.port()) + "/hang');\n"
      "const live = new WebSocket('ws://127.0.0.1:" + std::to_string(echo_server.port()) + "/g1');\n"
      "live.onopen = () => live.send('g1-ping');\n"
      "live.onmessage = (e) => { out.set('g1:' + e.data); live.send('g1-loop'); };\n"
      "void stalled;\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  const t = element('text');\n"
      "  insert(t, () => out());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  // Generation 2 verifies clean recovery after hot reload cancelled gen1's sockets.
  const std::string gen2 =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, append, insert } from 'cppsh:rt';\n"
      "const out = signal('gen2-wait');\n"
      "const stalled2 = new WebSocket('ws://127.0.0.1:" + std::to_string(stall_server.port()) + "/hang2');\n"
      "const live2 = new WebSocket('ws://127.0.0.1:" + std::to_string(echo_server.port()) + "/g2');\n"
      "live2.onopen = () => live2.send('g2-hello');\n"
      "live2.onmessage = (e) => out.set('g2:' + e.data);\n"
      "void stalled2;\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  const t = element('text');\n"
      "  insert(t, () => out());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  // Independent second Engine instance running concurrently!
  const std::string eng2_bundle =
      "import { mount, signal } from 'cppsh';\n"
      "import { element, append, insert } from 'cppsh:rt';\n"
      "const out = signal('eng2-wait');\n"
      "const ws = new WebSocket('ws://127.0.0.1:" + std::to_string(echo_server.port()) + "/eng2');\n"
      "ws.onopen = () => ws.send('isolated-ok');\n"
      "ws.onmessage = (e) => out.set('eng2:' + e.data);\n"
      "mount(() => {\n"
      "  const root = element('view');\n"
      "  const t = element('text');\n"
      "  insert(t, () => out());\n"
      "  append(root, t);\n"
      "  return root;\n"
      "});\n";

  {
    Engine e1(make_cfg(&text1));
    Engine e2(make_cfg(&text2));

    e1.load_module(gen1, "gen1.js");
    e2.load_module(eng2_bundle, "eng2.js");

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() {
        return text1.starts_with("g1:") && text2 == "eng2:isolated-ok";
      }));
    }

    // Hot reload e1 while its sockets are stalled & actively streaming!
    e1.reload_module(gen2, "gen2.js");
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() {
        return text1 == "g2:g2-hello";
      }));
    }

    // Abruptly stop e1 while stalled2 is still stuck in CONNECTING and live2 is OPEN!
    auto t0 = std::chrono::steady_clock::now();
    e1.stop();
    auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
    CHECK(stop_ms < 1000);  // Must wake & join promptly, never block on 15s connect timeout!

    // e2 remains completely unaffected and shuts down cleanly on its own.
    e2.stop();
  }

  CHECK(errors.empty());
  CHECK(stall_server.accepted_count() >= 1);
}

TEST_CASE("WebSocket constructor accepts URL instance") {
  std::vector<WsConnectRequest> connects;
  HeadlessEngine::Options opts;
  opts.ws_transport.connect = [&](uint64_t, WsConnectRequest req) {
    connects.push_back(std::move(req));
  };

  constexpr const char* kBundle = R"js(
import { mount } from "cppsh";
import { element } from "cppsh:rt";

const u = new URL("ws://127.0.0.1:9000/chat?room=ade");
const ws = new WebSocket(u);
if (ws.url !== "ws://127.0.0.1:9000/chat?room=ade") {
  throw new Error("unexpected ws.url: " + ws.url);
}
mount(() => element("view"));
)js";

  HeadlessEngine engine(std::move(opts));
  auto init = engine.load_module(kBundle, "ws_url_obj.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  REQUIRE(connects.size() == 1);
  CHECK(connects[0].url == "ws://127.0.0.1:9000/chat?room=ade");
}
