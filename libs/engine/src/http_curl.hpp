#pragma once

#include "cppsh/js/runtime.hpp"

namespace cppsh::detail {

// Performs a blocking HTTP request using libcurl (called on a background worker thread).
HttpResponse perform_curl_request(const HttpRequest& req);

}  // namespace cppsh::detail
