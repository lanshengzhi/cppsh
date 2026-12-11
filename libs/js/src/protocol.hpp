#pragma once

#include "cppsh/core/style.hpp"

#include <quickjs.h>

namespace cppsh::detail {

// Decodes a JS style object directly into a C++ Style without JSON serialization.
Style decode_style_object(JSContext* ctx, JSValueConst obj);

}  // namespace cppsh::detail
