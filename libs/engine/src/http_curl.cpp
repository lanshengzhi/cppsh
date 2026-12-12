#include "http_curl.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>

namespace cppsh::detail {

void ensure_curl_global_init() {
  static std::once_flag once;
  std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

namespace {

size_t write_body_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* body = static_cast<std::string*>(userdata);
  size_t total = size * nmemb;
  body->append(ptr, total);
  return total;
}

size_t write_header_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* headers = static_cast<std::unordered_map<std::string, std::string>*>(userdata);
  size_t total = size * nmemb;
  std::string_view line(ptr, total);
  auto colon = line.find(':');
  if (colon != std::string_view::npos) {
    std::string key(line.substr(0, colon));
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    std::string_view val = line.substr(colon + 1);
    while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
    while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) {
      val.remove_suffix(1);
    }
    (*headers)[std::move(key)] = std::string(val);
  }
  return total;
}

int xferinfo_cancel_cb(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  auto* cancel = static_cast<const std::atomic<bool>*>(clientp);
  return (cancel && cancel->load(std::memory_order_relaxed)) ? 1 : 0;
}

struct TransferKey {
  uint64_t generation = 0;
  uint64_t fetch_id = 0;
  bool operator==(const TransferKey&) const noexcept = default;
};

struct TransferKeyHash {
  size_t operator()(const TransferKey& k) const noexcept {
    size_t h1 = std::hash<uint64_t>{}(k.generation);
    size_t h2 = std::hash<uint64_t>{}(k.fetch_id);
    return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
  }
};

struct ActiveTransfer {
  uint64_t generation = 0;
  uint64_t fetch_id = 0;
  HttpRequest req;
  CurlStreamCallbacks callbacks;

  CURL* easy = nullptr;
  struct curl_slist* hdr_list = nullptr;

  int status_code = 0;
  std::string status_text;
  std::unordered_map<std::string, std::string> headers;
  bool headers_emitted = false;
  bool cancelled = false;

  void emit_headers_now() {
    if (headers_emitted || cancelled) return;
    int code = status_code;
    if (code == 0 && easy) {
      long curl_code = 0;
      curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &curl_code);
      code = static_cast<int>(curl_code);
    }
    HttpResponseHead head;
    head.status = code;
    head.ok = (code >= 200 && code < 300);
    head.status_text = !status_text.empty() ? status_text : (head.ok ? "OK" : "Error");
    head.headers = headers;
    headers_emitted = true;
    if (callbacks.on_headers) {
      callbacks.on_headers(std::move(head));
    }
  }
};

size_t stream_header_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* t = static_cast<ActiveTransfer*>(userdata);
  size_t total = size * nmemb;
  if (!t || t->cancelled) return 0;

  std::string_view line(ptr, total);
  if (line.starts_with("HTTP/")) {
    t->headers.clear();
    t->status_code = 0;
    t->status_text.clear();
    auto sp = line.find(' ');
    if (sp != std::string_view::npos) {
      std::string_view rest = line.substr(sp + 1);
      while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
      int code = 0;
      size_t pos = 0;
      while (pos < rest.size() && rest[pos] >= '0' && rest[pos] <= '9') {
        code = code * 10 + (rest[pos] - '0');
        ++pos;
      }
      t->status_code = code;
      rest.remove_prefix(pos);
      while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
      while (!rest.empty() && (rest.back() == '\r' || rest.back() == '\n' || rest.back() == ' ')) {
        rest.remove_suffix(1);
      }
      t->status_text = std::string(rest);
    }
    return total;
  }

  if (line == "\r\n" || line == "\n") {
    int code = t->status_code;
    if (code == 0 && t->easy) {
      long curl_code = 0;
      curl_easy_getinfo(t->easy, CURLINFO_RESPONSE_CODE, &curl_code);
      code = static_cast<int>(curl_code);
    }
    bool is_info = (code >= 100 && code < 200);
    bool is_redirect = (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) &&
                       t->headers.contains("location");
    if (!is_info && !is_redirect) {
      t->emit_headers_now();
    }
    return total;
  }

  auto colon = line.find(':');
  if (colon != std::string_view::npos) {
    std::string key(line.substr(0, colon));
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    std::string_view val = line.substr(colon + 1);
    while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
    while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) {
      val.remove_suffix(1);
    }
    t->headers[std::move(key)] = std::string(val);
  }
  return total;
}

size_t stream_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* t = static_cast<ActiveTransfer*>(userdata);
  size_t total = size * nmemb;
  if (!t || t->cancelled) return 0;

  if (!t->headers_emitted) {
    t->emit_headers_now();
  }
  if (total > 0 && t->callbacks.on_chunk) {
    std::vector<uint8_t> chunk(reinterpret_cast<const uint8_t*>(ptr),
                               reinterpret_cast<const uint8_t*>(ptr) + total);
    t->callbacks.on_chunk(std::move(chunk));
  }
  return total;
}

}  // namespace

HttpResponse perform_curl_request(const HttpRequest& req, const std::atomic<bool>* cancel_flag) {
  ensure_curl_global_init();

  HttpResponse resp;
  if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
    resp.error = "request cancelled";
    return resp;
  }

  CURL* curl = curl_easy_init();
  if (!curl) {
    resp.error = "curl_easy_init failed";
    return resp;
  }

  curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body_cb);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, write_header_cb);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp.headers);

  if (cancel_flag) {
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferinfo_cancel_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(cancel_flag));
  }

  if (!req.method.empty() && req.method != "GET") {
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, req.method.c_str());
  }
  if (!req.body.empty()) {
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(req.body.size()));
  }

  struct curl_slist* hdr_list = nullptr;
  for (const auto& [k, v] : req.headers) {
    std::string line = k + ": " + v;
    hdr_list = curl_slist_append(hdr_list, line.c_str());
  }
  if (hdr_list) {
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr_list);
  }

  CURLcode rc = curl_easy_perform(curl);
  if (rc != CURLE_OK) {
    resp.error = curl_easy_strerror(rc);
  } else {
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    resp.status = static_cast<int>(code);
    resp.ok = (resp.status >= 200 && resp.status < 300);
    resp.status_text = resp.ok ? "OK" : "Error";
  }

  if (hdr_list) curl_slist_free_all(hdr_list);
  curl_easy_cleanup(curl);
  return resp;
}

// ==================== CurlHttpRunner ====================

struct CurlHttpRunner::Impl {
  struct OpStart {
    uint64_t generation = 0;
    uint64_t fetch_id = 0;
    HttpRequest req;
    CurlStreamCallbacks callbacks;
  };
  struct OpCancel {
    uint64_t generation = 0;
    uint64_t fetch_id = 0;
  };
  struct OpCancelGen {
    uint64_t generation = 0;
  };
  using Op = std::variant<OpStart, OpCancel, OpCancelGen>;

  std::mutex mu;
  std::deque<Op> ops;
  CURLM* multi = nullptr;
  std::thread io_thread;
  bool started = false;
  bool stopped = false;

  void ensure_started_locked() {
    if (started || stopped) return;
    ensure_curl_global_init();
    multi = curl_multi_init();
    if (!multi) return;
    started = true;
    io_thread = std::thread([this]() { io_loop(); });
  }

  void wakeup_locked() {
    if (multi && !stopped) {
      curl_multi_wakeup(multi);
    }
  }

  void io_loop() {
    std::unordered_map<CURL*, std::unique_ptr<ActiveTransfer>> by_easy;
    std::unordered_map<TransferKey, CURL*, TransferKeyHash> by_key;

    auto teardown_transfer = [&](CURL* easy) {
      auto it = by_easy.find(easy);
      if (it == by_easy.end()) return;
      auto& t = it->second;
      t->cancelled = true;
      by_key.erase(TransferKey{t->generation, t->fetch_id});
      curl_multi_remove_handle(multi, easy);
      if (t->hdr_list) {
        curl_slist_free_all(t->hdr_list);
        t->hdr_list = nullptr;
      }
      curl_easy_cleanup(easy);
      t->easy = nullptr;
      by_easy.erase(it);
    };

    for (;;) {
      std::deque<Op> local_ops;
      bool should_stop = false;
      {
        std::lock_guard lock(mu);
        should_stop = stopped;
        local_ops.swap(ops);
      }
      if (should_stop) break;

      for (auto& op : local_ops) {
        if (auto* st = std::get_if<OpStart>(&op)) {
          CURL* easy = curl_easy_init();
          if (!easy) {
            if (st->callbacks.on_end) st->callbacks.on_end("curl_easy_init failed");
            continue;
          }
          auto t = std::make_unique<ActiveTransfer>();
          t->generation = st->generation;
          t->fetch_id = st->fetch_id;
          t->req = std::move(st->req);
          t->callbacks = std::move(st->callbacks);
          t->easy = easy;

          curl_easy_setopt(easy, CURLOPT_URL, t->req.url.c_str());
          curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
          curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 10L);
          curl_easy_setopt(easy, CURLOPT_TIMEOUT, 0L);
          curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
          curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
          curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, stream_header_cb);
          curl_easy_setopt(easy, CURLOPT_HEADERDATA, t.get());
          curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, stream_write_cb);
          curl_easy_setopt(easy, CURLOPT_WRITEDATA, t.get());
          curl_easy_setopt(easy, CURLOPT_PRIVATE, t.get());

          if (!t->req.method.empty() && t->req.method != "GET") {
            curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, t->req.method.c_str());
          }
          if (!t->req.body.empty()) {
            curl_easy_setopt(easy, CURLOPT_POSTFIELDS, t->req.body.data());
            curl_easy_setopt(
                easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(t->req.body.size()));
          }
          for (const auto& [k, v] : t->req.headers) {
            std::string line = k + ": " + v;
            t->hdr_list = curl_slist_append(t->hdr_list, line.c_str());
          }
          if (t->hdr_list) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, t->hdr_list);
          }

          CURLMcode mc = curl_multi_add_handle(multi, easy);
          if (mc != CURLM_OK) {
            if (t->hdr_list) curl_slist_free_all(t->hdr_list);
            curl_easy_cleanup(easy);
            if (t->callbacks.on_end) t->callbacks.on_end(curl_multi_strerror(mc));
            continue;
          }

          TransferKey key{t->generation, t->fetch_id};
          by_key[key] = easy;
          by_easy[easy] = std::move(t);
        } else if (auto* cn = std::get_if<OpCancel>(&op)) {
          TransferKey key{cn->generation, cn->fetch_id};
          if (auto kit = by_key.find(key); kit != by_key.end()) {
            teardown_transfer(kit->second);
          }
        } else if (auto* cg = std::get_if<OpCancelGen>(&op)) {
          std::vector<CURL*> to_remove;
          for (const auto& [easy, t] : by_easy) {
            if (t->generation == cg->generation) {
              to_remove.push_back(easy);
            }
          }
          for (CURL* easy : to_remove) {
            teardown_transfer(easy);
          }
        }
      }

      if (!by_easy.empty()) {
        int still_running = 0;
        curl_multi_perform(multi, &still_running);

        int msgs_left = 0;
        while (CURLMsg* msg = curl_multi_info_read(multi, &msgs_left)) {
          if (msg->msg != CURLMSG_DONE) continue;
          CURL* easy = msg->easy_handle;
          CURLcode rc = msg->data.result;
          auto it = by_easy.find(easy);
          if (it != by_easy.end()) {
            auto t = std::move(it->second);
            by_key.erase(TransferKey{t->generation, t->fetch_id});
            by_easy.erase(it);

            curl_multi_remove_handle(multi, easy);

            if (!t->cancelled) {
              if (rc != CURLE_OK) {
                if (t->callbacks.on_end) {
                  t->callbacks.on_end(curl_easy_strerror(rc));
                }
              } else {
                if (!t->headers_emitted) {
                  t->emit_headers_now();
                }
                if (t->callbacks.on_end) {
                  t->callbacks.on_end({});
                }
              }
            }

            if (t->hdr_list) {
              curl_slist_free_all(t->hdr_list);
              t->hdr_list = nullptr;
            }
            curl_easy_cleanup(easy);
            t->easy = nullptr;
          }
        }
      }

      {
        std::lock_guard lock(mu);
        if (stopped || !ops.empty()) continue;
      }

      int numfds = 0;
      curl_multi_poll(multi, nullptr, 0, 1000, &numfds);
    }

    // Tear down all remaining active transfers cleanly on stop.
    std::vector<CURL*> remaining;
    remaining.reserve(by_easy.size());
    for (const auto& [easy, _] : by_easy) remaining.push_back(easy);
    for (CURL* easy : remaining) {
      teardown_transfer(easy);
    }
  }
};

CurlHttpRunner::CurlHttpRunner() : impl_(std::make_unique<Impl>()) {}

CurlHttpRunner::~CurlHttpRunner() {
  stop();
}

void CurlHttpRunner::start(uint64_t generation,
                           uint64_t fetch_id,
                           HttpRequest req,
                           CurlStreamCallbacks callbacks) {
  std::lock_guard lock(impl_->mu);
  if (impl_->stopped) return;
  impl_->ensure_started_locked();
  if (!impl_->started) {
    if (callbacks.on_end) callbacks.on_end("curl_multi_init failed");
    return;
  }
  impl_->ops.push_back(Impl::OpStart{generation, fetch_id, std::move(req), std::move(callbacks)});
  impl_->wakeup_locked();
}

void CurlHttpRunner::cancel(uint64_t generation, uint64_t fetch_id) {
  std::lock_guard lock(impl_->mu);
  if (impl_->stopped || !impl_->started) return;
  impl_->ops.push_back(Impl::OpCancel{generation, fetch_id});
  impl_->wakeup_locked();
}

void CurlHttpRunner::cancel_generation(uint64_t generation) {
  std::lock_guard lock(impl_->mu);
  if (impl_->stopped || !impl_->started) return;
  impl_->ops.push_back(Impl::OpCancelGen{generation});
  impl_->wakeup_locked();
}

void CurlHttpRunner::stop() {
  if (!impl_) return;
  {
    std::lock_guard lock(impl_->mu);
    if (impl_->stopped) return;
    impl_->stopped = true;
    impl_->ops.clear();
    if (impl_->multi) {
      curl_multi_wakeup(impl_->multi);
    }
  }
  if (impl_->io_thread.joinable()) {
    impl_->io_thread.join();
  }
  if (impl_->multi) {
    curl_multi_cleanup(impl_->multi);
    impl_->multi = nullptr;
  }
}

}  // namespace cppsh::detail
