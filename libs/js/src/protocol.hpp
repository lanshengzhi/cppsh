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

}  // namespace cppsh::detail
