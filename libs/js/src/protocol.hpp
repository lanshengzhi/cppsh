#pragma once

#include "atoms.hpp"
#include "cppsh/core/animation.hpp"
#include "cppsh/core/extension.hpp"
#include "cppsh/core/style.hpp"

#include <quickjs.h>

#include <optional>
#include <vector>

namespace cppsh::detail {

struct DecodedAnimBinding {
  AnimId anim_id = kInvalidAnimId;
  AnimProp prop = AnimProp::Opacity;
  std::optional<InterpolateRange> range;
};

// Decodes a JS style object or nested style array (`[a, cond && b]`) directly into a C++ Style
// using pre-interned JSAtoms (O(actual keys), zero JSON, zero unnecessary string allocs).
// Optionally extracts any Animated bindings found in `opacity` or `transform`.
Style decode_style_value(JSContext* ctx,
                         JSValueConst val,
                         const AtomTable& atoms,
                         std::vector<DecodedAnimBinding>* out_anim = nullptr);

// Bidirectional conversion between QuickJS values and platform-independent NativeValue.
NativeValue js_to_native_value(JSContext* ctx, JSValueConst val, int depth = 0);
JSValue native_value_to_js(JSContext* ctx, const NativeValue& val);

enum class JsBufferResult : uint8_t {
  Ok,         // Valid ArrayBuffer, TypedArray, or DataView
  NotBuffer,  // Input is not a buffer/view type (no JS exception pending)
  Exception,  // Detached/corrupt buffer or property error (JS exception pending on ctx)
};

// Zero-copy RAII view over a JS ArrayBuffer, TypedArray, or DataView.
struct JsBufferView {
  JSContext* ctx = nullptr;
  const uint8_t* data = nullptr;
  size_t length = 0;
  JSValue owner_ab = JS_UNDEFINED;
  JsBufferResult status = JsBufferResult::NotBuffer;

  JsBufferView() = default;
  ~JsBufferView() { reset(); }
  JsBufferView(const JsBufferView&) = delete;
  JsBufferView& operator=(const JsBufferView&) = delete;
  JsBufferView(JsBufferView&& o) noexcept
      : ctx(o.ctx), data(o.data), length(o.length), owner_ab(o.owner_ab), status(o.status) {
    o.ctx = nullptr;
    o.data = nullptr;
    o.length = 0;
    o.owner_ab = JS_UNDEFINED;
  }
  JsBufferView& operator=(JsBufferView&& o) noexcept {
    if (this != &o) {
      reset();
      ctx = o.ctx;
      data = o.data;
      length = o.length;
      owner_ab = o.owner_ab;
      status = o.status;
      o.ctx = nullptr;
      o.data = nullptr;
      o.length = 0;
      o.owner_ab = JS_UNDEFINED;
    }
    return *this;
  }

  void reset() noexcept {
    if (ctx && !JS_IsUndefined(owner_ab)) {
      JS_FreeValue(ctx, owner_ab);
    }
    ctx = nullptr;
    data = nullptr;
    length = 0;
    owner_ab = JS_UNDEFINED;
  }

  [[nodiscard]] bool ok() const noexcept { return status == JsBufferResult::Ok; }
};

// Extracts a zero-copy byte slice from an ArrayBuffer, TypedArray, or DataView.
JsBufferView extract_js_buffer_view(JSContext* ctx, JSValueConst val);

// Copies bytes from an ArrayBuffer, TypedArray, or DataView into `out`.
// Returns true on success; clears any pending exception and returns false otherwise.
bool copy_js_buffer_bytes(JSContext* ctx, JSValueConst val, std::vector<uint8_t>& out);

}  // namespace cppsh::detail
