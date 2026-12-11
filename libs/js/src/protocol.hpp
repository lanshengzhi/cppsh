#pragma once

#include "cppsh/core/extension.hpp"
#include "cppsh/core/style.hpp"

#include <quickjs.h>

namespace cppsh::detail {

// Decodes a JS style object directly into a C++ Style without JSON serialization.
Style decode_style_object(JSContext* ctx, JSValueConst obj);

// Bidirectional conversion between QuickJS values and platform-independent NativeValue.
NativeValue js_to_native_value(JSContext* ctx, JSValueConst val, int depth = 0);
JSValue native_value_to_js(JSContext* ctx, const NativeValue& val);

}  // namespace cppsh::detail
