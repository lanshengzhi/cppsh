#pragma once

#include "cppsh/js/runtime.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cppsh::detail {

// Process-wide thread-safe one-time libcurl initialization shared by HTTP and WebSocket runners.
void ensure_curl_global_init();

HttpResponse perform_curl_request(const HttpRequest& req,
                                  const std::atomic<bool>* cancel_flag = nullptr);

struct CurlStreamCallbacks {
  std::function<void(HttpResponseHead)> on_headers;
  std::function<void(std::vector<uint8_t>)> on_chunk;
  std::function<void(std::string error)> on_end;
};

// Per-Engine multiplexed non-blocking HTTP/SSE runner backed by libcurl's curl_multi.
// Lazily spawns a single background I/O thread on first start() and joins cleanly on stop().
// Zero global mutable state; arbitrarily many concurrent SSE streams never starve normal fetches.
class CurlHttpRunner {
 public:
  CurlHttpRunner();
  ~CurlHttpRunner();

  CurlHttpRunner(const CurlHttpRunner&) = delete;
  CurlHttpRunner& operator=(const CurlHttpRunner&) = delete;

  void start(uint64_t generation,
             uint64_t fetch_id,
             HttpRequest req,
             CurlStreamCallbacks callbacks);

  void cancel(uint64_t generation, uint64_t fetch_id);
  void cancel_generation(uint64_t generation);
  void stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace cppsh::detail
