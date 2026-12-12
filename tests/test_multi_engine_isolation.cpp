#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/cppsh_view.hpp"
#include "cppsh/platform/linux/pango_text.hpp"
#include "cppsh/platform/linux/svg_raster.hpp"

#include <doctest/doctest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace cppsh;

namespace {

bool wait_for_text(std::mutex& mu,
                   std::condition_variable& cv,
                   std::string& observed,
                   const std::string& expected,
                   std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
  std::unique_lock lock(mu);
  return cv.wait_for(lock, timeout, [&]() { return observed == expected; });
}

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

bool send_all_fd(int fd, const void* data, size_t len) {
  const auto* p = static_cast<const uint8_t*>(data);
  size_t off = 0;
  while (off < len) {
    ssize_t n = ::send(fd, p + off, len - off, MSG_NOSIGNAL);
    if (n <= 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

bool recv_exact_fd(int fd, uint8_t* dst, size_t len, const std::atomic<bool>& stop) {
  size_t got = 0;
  while (got < len && !stop.load(std::memory_order_relaxed)) {
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    int rc = ::poll(&pfd, 1, 25);
    if (rc < 0) return false;
    if (rc == 0) continue;
    ssize_t n = ::recv(fd, dst + got, len - got, 0);
    if (n <= 0) return false;
    got += static_cast<size_t>(n);
  }
  return got == len;
}

std::string make_http_chunk(std::string_view payload) {
  std::ostringstream oss;
  oss << std::hex << payload.size() << "\r\n" << payload << "\r\n";
  return oss.str();
}

// Multi-client loopback server serving both RFC 6455 WebSocket echo (/ws/*) and
// chunked streaming HTTP/SSE (/stream/*, /stall/*) concurrently for dual-Engine tests.
class DualProtocolLoopbackServer {
 public:
  DualProtocolLoopbackServer() {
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

  ~DualProtocolLoopbackServer() { stop(); }

  uint16_t port() const noexcept { return port_; }

  void stop() {
    if (stop_.exchange(true)) return;
    if (listen_fd_ >= 0) {
      ::shutdown(listen_fd_, SHUT_RDWR);
      ::close(listen_fd_);
      listen_fd_ = -1;
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    std::vector<std::thread> to_join;
    {
      std::lock_guard lock(clients_mu_);
      to_join.swap(client_threads_);
    }
    for (auto& t : to_join) {
      if (t.joinable()) t.join();
    }
  }

 private:
  void accept_loop() {
    while (!stop_.load(std::memory_order_relaxed)) {
      struct pollfd pfd{};
      pfd.fd = listen_fd_;
      pfd.events = POLLIN;
      int rc = ::poll(&pfd, 1, 25);
      if (rc <= 0) continue;
      int cfd = ::accept(listen_fd_, nullptr, nullptr);
      if (cfd < 0) continue;
      std::lock_guard lock(clients_mu_);
      client_threads_.emplace_back([this, cfd]() { handle_client(cfd); });
    }
  }

  void handle_client(int fd) {
    std::string req;
    req.reserve(512);
    char buf[512];
    while (req.find("\r\n\r\n") == std::string::npos && !stop_.load(std::memory_order_relaxed)) {
      struct pollfd pfd{};
      pfd.fd = fd;
      pfd.events = POLLIN;
      int rc = ::poll(&pfd, 1, 25);
      if (rc < 0) break;
      if (rc == 0) continue;
      ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.append(buf, static_cast<size_t>(n));
      if (req.size() > 16384) break;
    }

    auto line_end = req.find("\r\n");
    if (line_end == std::string::npos) {
      ::close(fd);
      return;
    }
    std::string_view req_line(req.data(), line_end);
    size_t sp1 = req_line.find(' ');
    size_t sp2 = (sp1 == std::string_view::npos) ? std::string_view::npos : req_line.find(' ', sp1 + 1);
    std::string path = (sp1 != std::string_view::npos && sp2 != std::string_view::npos)
                           ? std::string(req_line.substr(sp1 + 1, sp2 - sp1 - 1))
                           : "/";

    // Parse headers lowercase
    std::unordered_map<std::string, std::string> headers;
    size_t pos = line_end + 2;
    while (pos < req.size()) {
      size_t nl = req.find("\r\n", pos);
      if (nl == std::string::npos || nl == pos) break;
      std::string_view line(req.data() + pos, nl - pos);
      pos = nl + 2;
      size_t colon = line.find(':');
      if (colon == std::string_view::npos) continue;
      std::string k(line.substr(0, colon));
      std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
      });
      std::string_view v = line.substr(colon + 1);
      while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
      headers[std::move(k)] = std::string(v);
    }

    if (headers.contains("sec-websocket-key")) {
      handle_websocket(fd, headers["sec-websocket-key"]);
    } else if (path.starts_with("/stream/")) {
      std::string tag = path.substr(8);
      std::string hdr =
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "Connection: close\r\n\r\n";
      if (send_all_fd(fd, hdr.data(), hdr.size())) {
        for (int i = 1; i <= 3 && !stop_.load(std::memory_order_relaxed); ++i) {
          std::string chunk = make_http_chunk(tag + ":" + std::to_string(i) + ";");
          if (!send_all_fd(fd, chunk.data(), chunk.size())) break;
          std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
        static constexpr std::string_view kZero = "0\r\n\r\n";
        (void)send_all_fd(fd, kZero.data(), kZero.size());
      }
    } else if (path.starts_with("/stall/")) {
      std::string hdr =
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "Connection: close\r\n\r\n";
      if (send_all_fd(fd, hdr.data(), hdr.size())) {
        std::string first = make_http_chunk("stalled:start\n");
        (void)send_all_fd(fd, first.data(), first.size());
        // Wait until peer cancels/closes or server stops
        while (!stop_.load(std::memory_order_relaxed)) {
          struct pollfd pfd{};
          pfd.fd = fd;
          pfd.events = POLLIN | POLLHUP | POLLERR;
          int rc = ::poll(&pfd, 1, 20);
          if (rc > 0) {
            char tmp[32];
            ssize_t n = ::recv(fd, tmp, sizeof(tmp), MSG_DONTWAIT);
            if (n <= 0) break;
          }
        }
      }
    } else {
      static constexpr std::string_view kNotFound =
          "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      (void)send_all_fd(fd, kNotFound.data(), kNotFound.size());
    }
    ::close(fd);
  }

  void handle_websocket(int fd, const std::string& ws_key) {
    std::string concat = ws_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    auto digest = sha1_bytes(concat);
    std::string accept = base64_encode(digest.data(), digest.size());
    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " +
        accept + "\r\n\r\n";
    if (!send_all_fd(fd, resp.data(), resp.size())) return;

    while (!stop_.load(std::memory_order_relaxed)) {
      uint8_t hdr[2];
      if (!recv_exact_fd(fd, hdr, 2, stop_)) break;
      uint8_t opcode = hdr[0] & 0x0Fu;
      bool masked = (hdr[1] & 0x80u) != 0;
      uint64_t plen = hdr[1] & 0x7Fu;
      if (plen == 126) {
        uint8_t ext[2];
        if (!recv_exact_fd(fd, ext, 2, stop_)) break;
        plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
      } else if (plen == 127) {
        uint8_t ext[8];
        if (!recv_exact_fd(fd, ext, 8, stop_)) break;
        plen = 0;
        for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
      }
      uint8_t mask[4]{};
      if (masked && !recv_exact_fd(fd, mask, 4, stop_)) break;
      std::vector<uint8_t> payload(static_cast<size_t>(plen));
      if (plen > 0 && !recv_exact_fd(fd, payload.data(), payload.size(), stop_)) break;
      if (masked) {
        for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i % 4];
      }

      if (opcode == 0x8) {
        // Echo close frame and exit
        std::vector<uint8_t> close_frame{0x88u, static_cast<uint8_t>(std::min<size_t>(payload.size(), 125))};
        close_frame.insert(close_frame.end(),
                           payload.begin(),
                           payload.begin() + static_cast<ptrdiff_t>(std::min<size_t>(payload.size(), 125)));
        (void)send_all_fd(fd, close_frame.data(), close_frame.size());
        break;
      }
      if (opcode == 0x1) {
        std::string echoed = "ws:" + std::string(reinterpret_cast<const char*>(payload.data()), payload.size());
        std::vector<uint8_t> frame;
        frame.push_back(0x81u);
        if (echoed.size() < 126) {
          frame.push_back(static_cast<uint8_t>(echoed.size()));
        } else {
          frame.push_back(126u);
          frame.push_back(static_cast<uint8_t>((echoed.size() >> 8) & 0xFFu));
          frame.push_back(static_cast<uint8_t>(echoed.size() & 0xFFu));
        }
        frame.insert(frame.end(), echoed.begin(), echoed.end());
        if (!send_all_fd(fd, frame.data(), frame.size())) break;
      }
    }
  }

  int listen_fd_ = -1;
  uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread accept_thread_;
  std::mutex clients_mu_;
  std::vector<std::thread> client_threads_;
};

std::string make_engine_bundle(const std::string& tag,
                               const std::string& version,
                               uint16_t port,
                               bool write_storage,
                               bool abort_stall_in_js) {
  std::ostringstream js;
  js << R"js(
import { mount, signal, Clipboard, Storage } from "cppsh";
import { notify, openExternal } from "cppsh/desktop";
import { element, text, append, insert } from "cppsh:rt";
import { getHostTag } from "host/ident";

const TAG = ")js" << tag << R"js(";
const VER = ")js" << version << R"js(";
const PORT = )js" << port << R"js(;
const WRITE_STORAGE = )js" << (write_storage ? "true" : "false") << R"js(;
const ABORT_STALL = )js" << (abort_stall_in_js ? "true" : "false") << R"js(;

if (WRITE_STORAGE) {
  Storage.set("owner", TAG);
}
const storedOwner = Storage.get("owner") || "missing";
const hostTag = getHostTag();

const ticks = signal(0);
const wsReply = signal("pending");
const sseData = signal("pending");
const deskStatus = signal("pending");
const abortStatus = signal(ABORT_STALL ? "pending" : "held");

const intervalId = setInterval(() => {
  ticks.update((n) => n + 1);
}, 12);

// Real loopback WebSocket
const ws = new WebSocket("ws://127.0.0.1:" + PORT + "/ws/" + TAG + "-" + VER);
ws.onopen = () => {
  ws.send(TAG + "-" + VER);
};
ws.onmessage = (ev) => {
  wsReply.set(String(ev.data));
  ws.close(1000, "done");
};

// Real loopback streaming fetch (SSE chunks)
(async () => {
  const resp = await fetch("http://127.0.0.1:" + PORT + "/stream/" + TAG + "-" + VER);
  const reader = resp.body.getReader();
  const dec = new TextDecoder();
  let acc = "";
  for (;;) {
    const r = await reader.read();
    if (r.done) break;
    acc += dec.decode(r.value, { stream: true });
  }
  acc += dec.decode();
  sseData.set(acc);
})();

// Long-lived stalled stream (either aborted by AbortController or cancelled on hot reload/stop)
const ac = new AbortController();
(async () => {
  try {
    const resp = await fetch("http://127.0.0.1:" + PORT + "/stall/" + TAG + "-" + VER, { signal: ac.signal });
    const reader = resp.body.getReader();
    for (;;) {
      const r = await reader.read();
      if (r.done) break;
    }
  } catch (_e) {
    abortStatus.set("aborted");
  }
})();
if (ABORT_STALL) {
  setTimeout(() => ac.abort("test-cancel"), 25);
}

// Per-Engine DesktopServices (Clipboard + notify + openExternal)
(async () => {
  await Clipboard.writeText("clip-" + TAG + "-" + VER);
  const readBack = await Clipboard.readText();
  await notify({ title: "title-" + TAG + "-" + VER, body: "body-" + TAG });
  await openExternal("https://example.invalid/" + TAG + "/" + VER);
  deskStatus.set(readBack);
})();

mount(() => {
  const root = element("view");
  const lbl = element("text");
  insert(lbl, () =>
    VER + ":" + TAG +
    "|host=" + hostTag +
    "|store=" + storedOwner +
    "|ticks=" + (ticks() >= 3 ? "ok" : String(ticks())) +
    "|ws=" + wsReply() +
    "|sse=" + sseData() +
    "|desk=" + deskStatus() +
    "|abort=" + abortStatus()
  );
  append(root, lbl);
  return root;
});
)js";
  return js.str();
}

}  // namespace

TEST_CASE("Multi-Engine isolation: default empty storage_path is isolated in-memory per Engine") {
  std::mutex mu1;
  std::condition_variable cv1;
  std::string text1;

  Engine::Config cfg1;
  cfg1.initial_viewport = Size{320.0f, 240.0f};
  // Deliberately leave cfg1.storage_path empty: must NOT share a global default file.
  cfg1.on_mount = [&](MountBatch batch) {
    std::lock_guard lock(mu1);
    for (const auto& item : batch.items) {
      if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
        if (tl->layout) text1 = tl->layout->content.plain_text();
      }
    }
    cv1.notify_all();
  };

  constexpr const char* kWriterJs = R"js(
import { mount, Storage } from "cppsh";
import { element, text, append } from "cppsh:rt";

Storage.set("isolation_probe_key", "from-engine-1");
mount(() => {
  const root = element("view");
  const lbl = element("text");
  append(lbl, text("e1=" + Storage.get("isolation_probe_key")));
  append(root, lbl);
  return root;
});
)js";

  {
    Engine eng1(std::move(cfg1));
    eng1.load_module(kWriterJs, "eng1.js");
    REQUIRE(wait_for_text(mu1, cv1, text1, "e1=from-engine-1"));
    eng1.stop();
  }

  std::mutex mu2;
  std::condition_variable cv2;
  std::string text2;

  Engine::Config cfg2;
  cfg2.initial_viewport = Size{320.0f, 240.0f};
  // Empty storage_path on a second Engine must start clean and NOT observe Engine 1's key.
  cfg2.on_mount = [&](MountBatch batch) {
    std::lock_guard lock(mu2);
    for (const auto& item : batch.items) {
      if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
        if (tl->layout) text2 = tl->layout->content.plain_text();
      }
    }
    cv2.notify_all();
  };

  constexpr const char* kReaderJs = R"js(
import { mount, Storage } from "cppsh";
import { element, text, append } from "cppsh:rt";

const val = Storage.get("isolation_probe_key");
mount(() => {
  const root = element("view");
  const lbl = element("text");
  append(lbl, text("e2=" + (val === null || val === undefined ? "empty" : val)));
  append(root, lbl);
  return root;
});
)js";

  {
    Engine eng2(std::move(cfg2));
    eng2.load_module(kReaderJs, "eng2.js");
    REQUIRE(wait_for_text(mu2, cv2, text2, "e2=empty"));
    eng2.stop();
  }
}

TEST_CASE("Multi-Surface isolation: SurfaceRenderCache isolates textures and fonts per Surface") {
  constexpr const char* kSvgA =
      "<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'>"
      "<rect width='16' height='16' fill='#ff0000'/></svg>";
  constexpr const char* kSvgB =
      "<svg xmlns='http://www.w3.org/2000/svg' width='24' height='24'>"
      "<circle cx='12' cy='12' r='10' fill='#00ff00'/></svg>";

  std::string err;
  GdkTexture* tex_a =
      linux_platform::rasterize_svg_to_texture(kSvgA, 16.0f, 16.0f, 1.0f, ResizeMode::Contain, &err);
  REQUIRE(tex_a != nullptr);
  GdkTexture* tex_b =
      linux_platform::rasterize_svg_to_texture(kSvgB, 24.0f, 24.0f, 2.0f, ResizeMode::Contain, &err);
  REQUIRE(tex_b != nullptr);

  auto cache_a = std::make_shared<linux_platform::SurfaceRenderCache>();
  auto cache_b = std::make_shared<linux_platform::SurfaceRenderCache>();

  cache_a->put_texture("shared_key", tex_a);
  CHECK(cache_a->texture_count() == 1);
  CHECK(cache_b->texture_count() == 0);
  CHECK(cache_b->get_texture("shared_key") == nullptr);

  cache_b->put_texture("shared_key", tex_b);
  GdkTexture* got_a = cache_a->get_texture("shared_key");
  GdkTexture* got_b = cache_b->get_texture("shared_key");
  REQUIRE(got_a != nullptr);
  REQUIRE(got_b != nullptr);
  CHECK(gdk_texture_get_width(got_a) == 16);
  CHECK(gdk_texture_get_width(got_b) == 48);
  g_object_unref(got_a);
  g_object_unref(got_b);

  // Fonts cached on Surface A must not leak into Surface B, and clearing A must not affect B.
  PangoFontMap* fm_a = pango_cairo_font_map_new();
  PangoContext* ctx_a = pango_font_map_create_context(fm_a);
  PangoFontMap* fm_b = pango_cairo_font_map_new();
  PangoContext* ctx_b = pango_font_map_create_context(fm_b);

  PangoFont* font_a = cache_a->get_font(ctx_a, "Sans 12px");
  REQUIRE(font_a != nullptr);
  CHECK(cache_a->font_count() == 1);
  CHECK(cache_b->font_count() == 0);

  PangoFont* font_b = cache_b->get_font(ctx_b, "Sans 12px");
  REQUIRE(font_b != nullptr);
  CHECK(font_a != font_b);
  CHECK(cache_b->font_count() == 1);

  cache_a->clear();
  CHECK(cache_a->font_count() == 0);
  CHECK(cache_a->texture_count() == 0);
  CHECK(cache_b->font_count() == 1);
  CHECK(cache_b->texture_count() == 1);

  g_object_unref(ctx_a);
  g_object_unref(fm_a);
  g_object_unref(ctx_b);
  g_object_unref(fm_b);
  g_object_unref(tex_a);
  g_object_unref(tex_b);
}

TEST_CASE("Multi-Engine concurrent stress: dual Engines with Pango, timers, WS, SSE, DesktopServices & hot reloads") {
  DualProtocolLoopbackServer server;
  const uint16_t port = server.port();

  const std::string store_a = "/tmp/cppsh_multi_iso_alpha.kv";
  const std::string store_b = "/tmp/cppsh_multi_iso_beta.kv";
  std::remove(store_a.c_str());
  std::remove(store_b.c_str());

  struct EngineProbe {
    std::string self_tag;
    std::string other_tag;
    std::mutex mu;
    std::condition_variable cv;
    std::string latest_text;
    std::vector<std::string> errors;
    std::string clipboard;
    std::vector<std::string> notifications;
    std::vector<std::string> opened_uris;
    bool saw_cross_talk = false;
  };

  auto probe_a = std::make_shared<EngineProbe>();
  probe_a->self_tag = "alpha";
  probe_a->other_tag = "beta";

  auto probe_b = std::make_shared<EngineProbe>();
  probe_b->self_tag = "beta";
  probe_b->other_tag = "alpha";

  auto make_config = [](const std::shared_ptr<EngineProbe>& probe,
                        const std::string& storage_path) {
    Engine::Config cfg;
    cfg.initial_viewport = Size{640.0f, 480.0f};
    cfg.storage_path = storage_path;
    // Each Engine gets its own isolated PangoTextEngine (own PangoCairoFontMap).
    cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };

    // Isolated per-Engine Host Module allowlist (ADR 0001).
    auto reg = std::make_shared<NativeRegistry>();
    std::string host_tag = probe->self_tag + "-host";
    reg->module("host/ident").fn("getHostTag", [host_tag](std::span<const NativeValue>) {
      return NativeValue(host_tag);
    });
    cfg.registry = reg;

    // Isolated per-Engine DesktopServices.
    cfg.desktop_services.clipboard_write_text =
        [probe](std::string text, std::function<void(DesktopVoidResult)> done) {
          {
            std::lock_guard lock(probe->mu);
            if (text.find(probe->other_tag) != std::string::npos) probe->saw_cross_talk = true;
            probe->clipboard = std::move(text);
          }
          if (done) done(DesktopVoidResult::success());
        };
    cfg.desktop_services.clipboard_read_text = [probe](std::function<void(DesktopStringResult)> done) {
      std::string val;
      {
        std::lock_guard lock(probe->mu);
        val = probe->clipboard;
      }
      if (done) done(DesktopStringResult::ok_value(std::move(val)));
    };
    cfg.desktop_services.notify = [probe](NotificationOptions opts,
                                          std::function<void(DesktopVoidResult)> done) {
      {
        std::lock_guard lock(probe->mu);
        if (opts.title.find(probe->other_tag) != std::string::npos ||
            opts.body.find(probe->other_tag) != std::string::npos) {
          probe->saw_cross_talk = true;
        }
        probe->notifications.push_back(opts.title);
      }
      if (done) done(DesktopVoidResult::success());
    };
    cfg.desktop_services.open_external = [probe](std::string uri,
                                                 std::function<void(DesktopVoidResult)> done) {
      {
        std::lock_guard lock(probe->mu);
        if (uri.find(probe->other_tag) != std::string::npos) probe->saw_cross_talk = true;
        probe->opened_uris.push_back(std::move(uri));
      }
      if (done) done(DesktopVoidResult::success());
    };

    cfg.on_mount = [probe](MountBatch batch) {
      std::lock_guard lock(probe->mu);
      for (const auto& item : batch.items) {
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout) {
            std::string txt = tl->layout->content.plain_text();
            if (txt.find(probe->other_tag) != std::string::npos) {
              probe->saw_cross_talk = true;
            }
            probe->latest_text = std::move(txt);
          }
        }
      }
      probe->cv.notify_all();
    };
    cfg.on_error = [probe](std::string err) {
      std::lock_guard lock(probe->mu);
      probe->errors.push_back(std::move(err));
      probe->cv.notify_all();
    };
    return cfg;
  };

  {
    Engine eng_a(make_config(probe_a, store_a));
    Engine eng_b(make_config(probe_b, store_b));

    // Start both Engines concurrently with timers, WebSocket, streaming fetch, AbortController,
    // DesktopServices, Host Module, and Storage.
    eng_a.load_module(
        make_engine_bundle("alpha", "v1", port, /*write_storage=*/true, /*abort_stall_in_js=*/true),
        "alpha_v1.js");
    eng_b.load_module(
        make_engine_bundle("beta", "v1", port, /*write_storage=*/true, /*abort_stall_in_js=*/false),
        "beta_v1.js");

    const std::string expect_a_v1 =
        "v1:alpha|host=alpha-host|store=alpha|ticks=ok|ws=ws:alpha-v1|"
        "sse=alpha-v1:1;alpha-v1:2;alpha-v1:3;|desk=clip-alpha-v1|abort=aborted";
    const std::string expect_b_v1 =
        "v1:beta|host=beta-host|store=beta|ticks=ok|ws=ws:beta-v1|"
        "sse=beta-v1:1;beta-v1:2;beta-v1:3;|desk=clip-beta-v1|abort=held";

    bool ok_a_v1 = wait_for_text(probe_a->mu, probe_a->cv, probe_a->latest_text, expect_a_v1,
                                 std::chrono::milliseconds(5000));
    CAPTURE(probe_a->latest_text);
    REQUIRE(ok_a_v1);
    bool ok_b_v1 = wait_for_text(probe_b->mu, probe_b->cv, probe_b->latest_text, expect_b_v1,
                                 std::chrono::milliseconds(5000));
    CAPTURE(probe_b->latest_text);
    REQUIRE(ok_b_v1);

    // Concurrent hot reloads + resize + theme updates across both Engines.
    eng_a.set_color_scheme(ColorScheme::Dark);
    eng_b.set_scale_factor(2.0f);
    eng_a.reload_module(
        make_engine_bundle("alpha", "v2", port, /*write_storage=*/false, /*abort_stall_in_js=*/false),
        "alpha_v2.js");
    eng_b.reload_module(
        make_engine_bundle("beta", "v2", port, /*write_storage=*/false, /*abort_stall_in_js=*/true),
        "beta_v2.js");

    const std::string expect_a_v2 =
        "v2:alpha|host=alpha-host|store=alpha|ticks=ok|ws=ws:alpha-v2|"
        "sse=alpha-v2:1;alpha-v2:2;alpha-v2:3;|desk=clip-alpha-v2|abort=held";
    const std::string expect_b_v2 =
        "v2:beta|host=beta-host|store=beta|ticks=ok|ws=ws:beta-v2|"
        "sse=beta-v2:1;beta-v2:2;beta-v2:3;|desk=clip-beta-v2|abort=aborted";

    bool ok_a_v2 = wait_for_text(probe_a->mu, probe_a->cv, probe_a->latest_text, expect_a_v2,
                                 std::chrono::milliseconds(5000));
    CAPTURE(probe_a->latest_text);
    REQUIRE(ok_a_v2);
    bool ok_b_v2 = wait_for_text(probe_b->mu, probe_b->cv, probe_b->latest_text, expect_b_v2,
                                 std::chrono::milliseconds(5000));
    CAPTURE(probe_b->latest_text);
    REQUIRE(ok_b_v2);

    // Stop both concurrently while active intervals and stalled SSE stream on eng_a are live!
    std::thread stop_a([&]() { eng_a.stop(); });
    std::thread stop_b([&]() { eng_b.stop(); });
    stop_a.join();
    stop_b.join();
  }

  server.stop();
  std::remove(store_a.c_str());
  std::remove(store_b.c_str());

  CHECK(probe_a->errors.empty());
  CHECK(probe_b->errors.empty());
  CHECK_FALSE(probe_a->saw_cross_talk);
  CHECK_FALSE(probe_b->saw_cross_talk);
  CHECK(probe_a->notifications.size() == 2);
  CHECK(probe_b->notifications.size() == 2);
  CHECK(probe_a->opened_uris.size() == 2);
  CHECK(probe_b->opened_uris.size() == 2);
  CHECK(probe_a->clipboard == "clip-alpha-v2");
  CHECK(probe_b->clipboard == "clip-beta-v2");
}
