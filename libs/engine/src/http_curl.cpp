#include "http_curl.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <mutex>

namespace cppsh::detail {

namespace {

void ensure_curl_global_init() {
  static std::once_flag once;
  std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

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

}  // namespace cppsh::detail
