#pragma once

#include "cppsh/js/runtime.hpp"

#include <atomic>

namespace cppsh::detail {

HttpResponse perform_curl_request(const HttpRequest& req,
                                  const std::atomic<bool>* cancel_flag = nullptr);

}  // namespace cppsh::detail
