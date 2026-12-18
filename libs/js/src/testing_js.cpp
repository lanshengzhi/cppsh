#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <sstream>
#include <thread>

#include "protocol.hpp"
#include "runtime_impl.hpp"

namespace cppsh {

namespace {

std::string json_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(c);
        }
    }
  }
  return out;
}

bool js_to_node_id(JSContext* ctx, JSValueConst val, NodeId& out) {
  if (!JS_IsNumber(val)) return false;
  double d = -1.0;
  if (JS_ToFloat64(ctx, &d, val) != 0 || !std::isfinite(d) || d < 0.0 ||
      d >= (static_cast<double>(std::numeric_limits<NodeId>::max()) + 1.0) ||
      d == static_cast<double>(kInvalidNodeId) || d != std::trunc(d)) {
    return false;
  }
  out = static_cast<NodeId>(d);
  return true;
}

NodeId unwrap_target(JSContext* ctx, JSValueConst val) {
  NodeId id = kInvalidNodeId;
  if (js_to_node_id(ctx, val, id)) return id;
  if (JS_IsObject(val) && !JS_IsNull(val)) {
    JSValue idv = JS_GetPropertyStr(ctx, val, "id");
    bool ok = js_to_node_id(ctx, idv, id);
    JS_FreeValue(ctx, idv);
    return ok ? id : kInvalidNodeId;
  }
  return kInvalidNodeId;
}

NativeValue call_test_bridge(JSContext* ctx, JsRuntime::Impl* self, const NativeValue& req) {
  if (!self->services.test_action) {
    return NativeValue::Object{{"error", "cppsh/testing requires a HeadlessEngine host"}};
  }
  return self->services.test_action(req);
}

JSValue bridge_to_js(JSContext* ctx, const NativeValue& res) {
  return detail::native_value_to_js(ctx, res);
}

void flush_engine(JSContext* ctx, JsRuntime::Impl* self) {
  if (self->services.flush_sync) self->services.flush_sync();
}

JSValue throw_if_error(JSContext* ctx, const NativeValue& res) {
  if (!res.is_object()) return JS_UNDEFINED;
  const auto& obj = res.as_object();
  auto it = obj.find("error");
  if (it != obj.end() && it->second.is_string() && !it->second.as_string().empty()) {
    return JS_ThrowInternalError(ctx, "%s", it->second.as_string().c_str());
  }
  return JS_UNDEFINED;
}

// ---- Test registration ----
JSValue js_test_register(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1])) {
    return JS_ThrowTypeError(ctx, "test(name, fn) expects a name and a function");
  }
  std::string name = js_to_std_string(ctx, argv[0]);
  if (!self->current_suite.empty()) {
    name = self->current_suite + " > " + name;
  }
  self->registered_tests.push_back(
      JsRuntime::Impl::RegisteredTest{self->current_suite, std::move(name), self->retain(argv[1])});
  return JS_UNDEFINED;
}

JSValue js_describe(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1])) {
    return JS_ThrowTypeError(ctx, "describe(name, fn) expects a name and a function");
  }
  std::string prev = self->current_suite;
  std::string title = js_to_std_string(ctx, argv[0]);
  self->current_suite = prev.empty() ? title : prev + " > " + title;
  JSValue res = JS_Call(ctx, argv[1], JS_UNDEFINED, 0, nullptr);
  self->current_suite = std::move(prev);
  if (JS_IsException(res)) return res;
  JS_FreeValue(ctx, res);
  return JS_UNDEFINED;
}

JSValue js_before_each(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "beforeEach(fn) expects a function");
  }
  self->before_each_hooks.push_back({self->current_suite, self->retain(argv[0])});
  return JS_UNDEFINED;
}

JSValue js_after_each(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "afterEach(fn) expects a function");
  }
  self->after_each_hooks.push_back({self->current_suite, self->retain(argv[0])});
  return JS_UNDEFINED;
}

// ---- Matchers ----
JSValue make_matchers(JSContext* ctx, JSValueConst actual, bool negate);

bool js_deep_equal(JSContext* ctx, JSValueConst a, JSValueConst b) {
  if (JS_IsStrictEqual(ctx, a, b)) return true;
  // NaN equals NaN in toEqual
  if (JS_IsNumber(a) && JS_IsNumber(b)) {
    double da = 0, db = 0;
    JS_ToFloat64(ctx, &da, a);
    JS_ToFloat64(ctx, &db, b);
    return std::isnan(da) && std::isnan(db);
  }
  // null, undefined, and functions are distinct values, never coerced through NativeValue.
  if (JS_IsNull(a) || JS_IsNull(b) || JS_IsUndefined(a) || JS_IsUndefined(b) ||
      JS_IsFunction(ctx, a) || JS_IsFunction(ctx, b) || !JS_IsObject(a) || !JS_IsObject(b)) {
    return false;
  }
  bool a_arr = JS_IsArray(a);
  if (a_arr != JS_IsArray(b)) return false;
  if (a_arr) {
    uint32_t la = 0, lb = 0;
    JSValue alen = JS_GetPropertyStr(ctx, a, "length");
    JSValue blen = JS_GetPropertyStr(ctx, b, "length");
    JS_ToUint32(ctx, &la, alen);
    JS_ToUint32(ctx, &lb, blen);
    JS_FreeValue(ctx, alen);
    JS_FreeValue(ctx, blen);
    if (la != lb) return false;
    for (uint32_t i = 0; i < la; ++i) {
      JSValue va = JS_GetPropertyUint32(ctx, a, i);
      JSValue vb = JS_GetPropertyUint32(ctx, b, i);
      bool eq = js_deep_equal(ctx, va, vb);
      JS_FreeValue(ctx, va);
      JS_FreeValue(ctx, vb);
      if (!eq) return false;
    }
    return true;
  }
  JSPropertyEnum* pa = nullptr;
  JSPropertyEnum* pb = nullptr;
  uint32_t ca = 0, cb = 0;
  int ra = JS_GetOwnPropertyNames(ctx, &pa, &ca, a, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY);
  int rb = ra == 0 ? JS_GetOwnPropertyNames(ctx, &pb, &cb, b, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
                   : -1;
  bool eq = ra == 0 && rb == 0 && ca == cb;
  for (uint32_t i = 0; i < ca; ++i) {
    if (eq && JS_HasProperty(ctx, b, pa[i].atom) <= 0) eq = false;
    if (eq) {
      JSValue va = JS_GetProperty(ctx, a, pa[i].atom);
      JSValue vb = JS_GetProperty(ctx, b, pa[i].atom);
      eq = js_deep_equal(ctx, va, vb);
      JS_FreeValue(ctx, va);
      JS_FreeValue(ctx, vb);
    }
    JS_FreeAtom(ctx, pa[i].atom);
  }
  for (uint32_t i = 0; i < cb; ++i)
    JS_FreeAtom(ctx, pb[i].atom);
  js_free(ctx, pa);
  js_free(ctx, pb);
  return eq;
}

JSValue matcher_fail(JSContext* ctx, const char* msg, JSValueConst actual, JSValueConst expected) {
  std::string got = js_to_std_string(ctx, actual);
  std::string want = js_to_std_string(ctx, expected);
  return JS_ThrowInternalError(ctx, "%s (expected: %s, received: %s)", msg, want.c_str(),
                               got.c_str());
}

struct MatcherInput {
  JSValue actual = JS_UNDEFINED;
  bool negate = false;
};

MatcherInput read_matcher_input(JSContext* ctx, JSValueConst this_val) {
  JSValue nv = JS_GetPropertyStr(ctx, this_val, "__negate");
  bool negate = JS_ToBool(ctx, nv) > 0;
  JS_FreeValue(ctx, nv);
  return MatcherInput{JS_GetPropertyStr(ctx, this_val, "__actual"), negate};
}

JSValue js_matcher_to_be_falsy(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
  auto [actual, negate] = read_matcher_input(ctx, this_val);
  bool falsy = JS_ToBool(ctx, actual) == 0;
  JS_FreeValue(ctx, actual);
  if (falsy == negate) {
    return JS_ThrowInternalError(
        ctx, "%s", negate ? "Expected value to be truthy" : "Expected value to be falsy");
  }
  return JS_UNDEFINED;
}

JSValue js_matcher_to_be(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
  auto [actual, negate] = read_matcher_input(ctx, this_val);
  bool eq = argc > 0 && JS_IsStrictEqual(ctx, actual, argv[0]);
  if (eq == negate) {
    JSValue err = matcher_fail(
        ctx, negate ? "Expected values not to be identical" : "Expected values to be identical",
        actual, argc > 0 ? argv[0] : JS_UNDEFINED);
    JS_FreeValue(ctx, actual);
    return err;
  }
  JS_FreeValue(ctx, actual);
  return JS_UNDEFINED;
}

JSValue js_matcher_to_equal(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
  auto [actual, negate] = read_matcher_input(ctx, this_val);
  bool eq = argc > 0 && js_deep_equal(ctx, actual, argv[0]);
  if (eq == negate) {
    JSValue err = matcher_fail(
        ctx, negate ? "Expected values not to deeply equal" : "Expected values to deeply equal",
        actual, argc > 0 ? argv[0] : JS_UNDEFINED);
    JS_FreeValue(ctx, actual);
    return err;
  }
  JS_FreeValue(ctx, actual);
  return JS_UNDEFINED;
}

JSValue js_matcher_to_be_truthy(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
  auto [actual, negate] = read_matcher_input(ctx, this_val);
  bool truthy = JS_ToBool(ctx, actual) > 0;
  JS_FreeValue(ctx, actual);
  if (truthy == negate) {
    return JS_ThrowInternalError(
        ctx, "%s", negate ? "Expected value to be falsy" : "Expected value to be truthy");
  }
  return JS_UNDEFINED;
}

JSValue js_matcher_to_contain(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
  auto [actual, negate] = read_matcher_input(ctx, this_val);
  bool found = false;
  if (JS_IsString(actual)) {
    std::string hay = js_to_std_string(ctx, actual);
    std::string needle = argc > 0 ? js_to_std_string(ctx, argv[0]) : "";
    found = hay.find(needle) != std::string::npos;
  } else if (JS_IsArray(actual)) {
    uint32_t len = 0;
    JSValue lv = JS_GetPropertyStr(ctx, actual, "length");
    JS_ToUint32(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    for (uint32_t i = 0; i < len && !found; ++i) {
      JSValue item = JS_GetPropertyUint32(ctx, actual, i);
      found = argc > 0 && JS_IsStrictEqual(ctx, item, argv[0]);
      JS_FreeValue(ctx, item);
    }
  }
  JS_FreeValue(ctx, actual);
  if (found == negate) {
    return JS_ThrowInternalError(
        ctx, "%s",
        negate ? "Expected value not to contain item" : "Expected value to contain item");
  }
  return JS_UNDEFINED;
}

JSValue js_matcher_get_not(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
  JSValue actual = JS_GetPropertyStr(ctx, this_val, "__actual");
  JSValue nv = JS_GetPropertyStr(ctx, this_val, "__negate");
  bool negate = !(JS_ToBool(ctx, nv) > 0);
  JS_FreeValue(ctx, nv);
  JSValue out = make_matchers(ctx, actual, negate);
  JS_FreeValue(ctx, actual);
  return out;
}

JSValue js_matcher_to_be_null(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
  auto [actual, negate] = read_matcher_input(ctx, this_val);
  bool is_null = JS_IsNull(actual);
  JS_FreeValue(ctx, actual);
  if (is_null == negate) {
    return JS_ThrowInternalError(
        ctx, "%s", negate ? "Expected value not to be null" : "Expected value to be null");
  }
  return JS_UNDEFINED;
}

JSValue js_matcher_to_be_greater_than(JSContext* ctx, JSValueConst this_val, int argc,
                                      JSValueConst* argv) {
  auto [actual, negate] = read_matcher_input(ctx, this_val);
  double a = 0, b = 0;
  JS_ToFloat64(ctx, &a, actual);
  if (argc > 0) JS_ToFloat64(ctx, &b, argv[0]);
  JS_FreeValue(ctx, actual);
  bool gt = a > b;
  if (gt == negate) {
    return JS_ThrowInternalError(
        ctx, "%s", negate ? "Expected value not to be greater" : "Expected value to be greater");
  }
  return JS_UNDEFINED;
}

JSValue make_matchers(JSContext* ctx, JSValueConst actual, bool negate) {
  JSValue obj = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, obj, "__actual", JS_DupValue(ctx, actual));
  JS_SetPropertyStr(ctx, obj, "__negate", JS_NewBool(ctx, negate));
  JSAtom not_atom = JS_NewAtom(ctx, "not");
  JS_DefinePropertyGetSet(ctx, obj, not_atom, JS_NewCFunction(ctx, &js_matcher_get_not, "not", 0),
                          JS_UNDEFINED, JS_PROP_ENUMERABLE);
  JS_FreeAtom(ctx, not_atom);
  JS_SetPropertyStr(ctx, obj, "toBe", JS_NewCFunction(ctx, &js_matcher_to_be, "toBe", 1));
  JS_SetPropertyStr(ctx, obj, "toEqual", JS_NewCFunction(ctx, &js_matcher_to_equal, "toEqual", 1));
  JS_SetPropertyStr(ctx, obj, "toBeTruthy",
                    JS_NewCFunction(ctx, &js_matcher_to_be_truthy, "toBeTruthy", 0));
  JS_SetPropertyStr(ctx, obj, "toBeFalsy",
                    JS_NewCFunction(ctx, &js_matcher_to_be_falsy, "toBeFalsy", 0));
  JS_SetPropertyStr(ctx, obj, "toContain",
                    JS_NewCFunction(ctx, &js_matcher_to_contain, "toContain", 1));
  JS_SetPropertyStr(ctx, obj, "toBeNull",
                    JS_NewCFunction(ctx, &js_matcher_to_be_null, "toBeNull", 0));
  JS_SetPropertyStr(ctx, obj, "toBeGreaterThan",
                    JS_NewCFunction(ctx, &js_matcher_to_be_greater_than, "toBeGreaterThan", 1));
  return obj;
}

JSValue js_expect(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  return make_matchers(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, false);
}

// ---- Render & queries ----
void unmount_root(JSContext* ctx, JsRuntime::Impl* self) {
  if (self->mount_owner.has_value()) {
    self->graph.dispose_owner(*self->mount_owner);
    self->mount_owner.reset();
  }
  if (kRootNodeId < self->node_children.size()) {
    auto kids = self->node_children[kRootNodeId];
    for (NodeId cid : kids)
      self->destroy_node_subtree(cid);
  }
  self->parent_children.erase(kRootNodeId);
  flush_engine(ctx, self);
}

JSValue js_render(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "render(ui) expects a component function");
  }
  unmount_root(ctx, self);
  if (argc > 1 && JS_IsObject(argv[1]) && !JS_IsNull(argv[1])) {
    JSValue wv = JS_GetPropertyStr(ctx, argv[1], "width");
    JSValue hv = JS_GetPropertyStr(ctx, argv[1], "height");
    double w = 480, h = 680;
    if (JS_IsNumber(wv)) JS_ToFloat64(ctx, &w, wv);
    if (JS_IsNumber(hv)) JS_ToFloat64(ctx, &h, hv);
    JS_FreeValue(ctx, wv);
    JS_FreeValue(ctx, hv);
    auto res = call_test_bridge(ctx, self,
                                NativeValue::Object{{"op", "resize"}, {"width", w}, {"height", h}});
    if (auto err = throw_if_error(ctx, res); JS_IsException(err)) return err;
  }
  JSValue res = self->js_mount(ctx, JS_UNDEFINED, 1, argv);
  if (JS_IsException(res)) return res;
  JS_FreeValue(ctx, res);
  flush_engine(ctx, self);
  JSValue out = JS_NewObject(ctx);
  NativeValue tree_res =
      call_test_bridge(ctx, self, NativeValue::Object{{"op", "query"}, {"by", "tree"}});
  if (auto err = throw_if_error(ctx, tree_res); JS_IsException(err)) {
    JS_FreeValue(ctx, out);
    return err;
  }
  JSValue container = (!tree_res.is_array() || tree_res.as_array().empty())
                          ? JS_NULL
                          : bridge_to_js(ctx, tree_res.as_array().front());
  JS_SetPropertyStr(ctx, out, "container", container);
  JS_SetPropertyStr(ctx, out, "unmount",
                    JS_NewCFunction(
                        ctx,
                        [](JSContext* c, JSValueConst, int, JSValueConst*) -> JSValue {
                          unmount_root(c, JsRuntime::Impl::from_ctx(c));
                          return JS_UNDEFINED;
                        },
                        "unmount", 0));
  return out;
}

JSValue js_test_cleanup(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  unmount_root(ctx, JsRuntime::Impl::from_ctx(ctx));
  return JS_UNDEFINED;
}

enum ScreenQueryMagic : int {
  kQueryByTestId = 0,
  kQueryByText = 1,
  kQueryByPlaceholder = 2,
  kQueryOptionalFlag = 10,  // added to base kind for queryBy*
};

enum EventActionMagic : int {
  kActionPress = 0,
  kActionTypeText = 1,
  kActionKeyDown = 2,
  kActionKeyUp = 3,
  kActionScroll = 4,
};

enum SimpleActionMagic : int {
  kActionAdvanceTime = 0,
  kActionSetColorScheme = 1,
  kActionSetClipboardText = 2,
  kActionEmitHostEvent = 3,
  kActionFlush = 4,
  kActionEmitWsEvent = 5,
};

JSValue js_screen_query(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  flush_engine(ctx, self);
  int kind = magic >= kQueryOptionalFlag ? magic - kQueryOptionalFlag : magic;
  std::string by =
      kind == kQueryByTestId ? "testID" : (kind == kQueryByText ? "text" : "placeholder");
  std::string val = argc > 0 ? js_to_std_string(ctx, argv[0]) : "";
  NativeValue res =
      call_test_bridge(ctx, self, NativeValue::Object{{"op", "query"}, {"by", by}, {"value", val}});
  if (auto err = throw_if_error(ctx, res); JS_IsException(err)) return err;
  if (!res.is_array() || res.as_array().empty()) {
    if (magic >= kQueryOptionalFlag) return JS_NULL;  // queryBy* variant
    return JS_ThrowInternalError(ctx, "Unable to find element by %s: '%s'", by.c_str(),
                                 val.c_str());
  }
  return bridge_to_js(ctx, NativeValue(res.as_array().front()));
}

JSValue js_screen_tree(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  flush_engine(ctx, self);
  NativeValue res =
      call_test_bridge(ctx, self, NativeValue::Object{{"op", "query"}, {"by", "tree"}});
  if (auto err = throw_if_error(ctx, res); JS_IsException(err)) return err;
  if (res.is_array() && !res.as_array().empty()) return bridge_to_js(ctx, res.as_array().front());
  return JS_NULL;
}

JSValue js_event_action(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  flush_engine(ctx, self);
  NativeValue::Object req;
  NodeId id = kInvalidNodeId;
  if (magic == kActionPress) {
    req["op"] = "press";
    id = argc > 0 ? unwrap_target(ctx, argv[0]) : kInvalidNodeId;
  } else if (magic == kActionTypeText) {
    req["op"] = "typeText";
    id = argc > 0 ? unwrap_target(ctx, argv[0]) : kInvalidNodeId;
    req["text"] = argc > 1 ? js_to_std_string(ctx, argv[1]) : "";
  } else if (magic == kActionKeyDown || magic == kActionKeyUp) {
    req["op"] = magic == kActionKeyDown ? "keyDown" : "keyUp";
    id = (argc > 0 && !JS_IsNull(argv[0])) ? unwrap_target(ctx, argv[0]) : kInvalidNodeId;
    req["key"] = argc > 1 ? js_to_std_string(ctx, argv[1]) : "";
    if (argc > 2 && JS_IsObject(argv[2]) && !JS_IsNull(argv[2])) {
      for (const char* mod : {"ctrl", "shift", "alt", "meta"}) {
        JSValue mv = JS_GetPropertyStr(ctx, argv[2], mod);
        if (JS_ToBool(ctx, mv) > 0) req[mod] = true;
        JS_FreeValue(ctx, mv);
      }
    }
  } else if (magic == kActionScroll) {
    req["op"] = "scroll";
    id = argc > 0 ? unwrap_target(ctx, argv[0]) : kInvalidNodeId;
    double dy = 0, dx = 0;
    if (argc > 1) JS_ToFloat64(ctx, &dy, argv[1]);
    if (argc > 2) JS_ToFloat64(ctx, &dx, argv[2]);
    req["dy"] = dy;
    req["dx"] = dx;
  }
  req["node"] = static_cast<double>(id);
  NativeValue res = call_test_bridge(ctx, self, req);
  if (auto err = throw_if_error(ctx, res); JS_IsException(err)) return err;
  return JS_UNDEFINED;
}

JSValue js_simple_action(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (magic == kActionAdvanceTime) {
    double ms = 0;
    if (argc > 0) JS_ToFloat64(ctx, &ms, argv[0]);
    if (auto err = throw_if_error(
            ctx,
            call_test_bridge(ctx, self, NativeValue::Object{{"op", "advanceTime"}, {"ms", ms}}));
        JS_IsException(err))
      return err;
  } else if (magic == kActionSetColorScheme) {
    if (auto err = throw_if_error(
            ctx,
            call_test_bridge(ctx, self,
                             NativeValue::Object{
                                 {"op", "setColorScheme"},
                                 {"scheme", argc > 0 ? js_to_std_string(ctx, argv[0]) : "light"}}));
        JS_IsException(err))
      return err;
  } else if (magic == kActionSetClipboardText) {
    if (auto err = throw_if_error(
            ctx, call_test_bridge(ctx, self,
                                  NativeValue::Object{
                                      {"op", "setClipboardText"},
                                      {"text", argc > 0 ? js_to_std_string(ctx, argv[0]) : ""}}));
        JS_IsException(err))
      return err;
  } else if (magic == kActionEmitHostEvent) {
    if (auto err = throw_if_error(
            ctx,
            call_test_bridge(
                ctx, self,
                NativeValue::Object{{"op", "emitHostEvent"},
                                    {"module", argc > 0 ? js_to_std_string(ctx, argv[0]) : ""},
                                    {"event", argc > 1 ? js_to_std_string(ctx, argv[1]) : ""},
                                    {"payload", argc > 2 ? detail::js_to_native_value(ctx, argv[2])
                                                         : NativeValue(nullptr)}}));
        JS_IsException(err))
      return err;
  } else if (magic == kActionEmitWsEvent) {
    double ws_id = 0;
    if (argc > 0) JS_ToFloat64(ctx, &ws_id, argv[0]);
    if (auto err = throw_if_error(
            ctx, call_test_bridge(ctx, self,
                                  NativeValue::Object{
                                      {"op", "emitWsEvent"},
                                      {"wsId", ws_id},
                                      {"event", argc > 1 ? detail::js_to_native_value(ctx, argv[1])
                                                         : NativeValue(nullptr)}}));
        JS_IsException(err))
      return err;
  } else if (magic == kActionFlush) {
    flush_engine(ctx, self);
  }
  return JS_UNDEFINED;
}

JSValue js_set_http_handler(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (self->test_http_handler) self->release(self->test_http_handler);
  self->test_http_handler = (argc > 0 && JS_IsFunction(ctx, argv[0])) ? self->retain(argv[0]) : 0;
  return JS_UNDEFINED;
}

JSValue js_set_ws_handler(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (self->test_ws_handler) self->release(self->test_ws_handler);
  self->test_ws_handler = (argc > 0 && JS_IsObject(argv[0])) ? self->retain(argv[0]) : 0;
  return JS_UNDEFINED;
}

JSValue js_mock_module(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = JsRuntime::Impl::from_ctx(ctx);
  if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1])) {
    return JS_ThrowTypeError(ctx, "mock.module(specifier, factory)");
  }
  if (!self->set_module_mock(js_to_std_string(ctx, argv[0]), argv[1])) {
    return JS_EXCEPTION;
  }
  return JS_UNDEFINED;
}

}  // namespace

void JsRuntime::Impl::set_node_test_id(NodeId id, JSValueConst val) {
  remove_node_test_id(id);
  if (JS_IsNull(val) || JS_IsUndefined(val) || !JS_IsString(val)) return;
  std::string tid = js_to_std_string(ctx, val);
  if (tid.empty()) return;
  node_test_ids[id] = tid;
  test_id_index[std::move(tid)] = id;
}

void JsRuntime::Impl::remove_node_test_id(NodeId id) noexcept {
  auto it = node_test_ids.find(id);
  if (it == node_test_ids.end()) return;
  auto idx = test_id_index.find(it->second);
  if (idx != test_id_index.end() && idx->second == id) test_id_index.erase(idx);
  node_test_ids.erase(it);
}

bool JsRuntime::Impl::set_module_mock(std::string_view specifier, JSValueConst factory) {
  JSValue obj = JS_Call(ctx, factory, JS_UNDEFINED, 0, nullptr);
  if (JS_IsException(obj)) {
    return false;
  }
  auto it = module_mock_handles.find(std::string(specifier));
  if (it != module_mock_handles.end()) release(it->second);
  module_mock_handles[std::string(specifier)] = retain(obj);
  JS_FreeValue(ctx, obj);
  return true;
}

void JsRuntime::Impl::clear_module_mocks() {
  for (auto& [_, handle] : module_mock_handles)
    release(handle);
  module_mock_handles.clear();
}

JSModuleDef* JsRuntime::Impl::create_mock_module(JSContext* ctx, const char* module_name) {
  JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_mock);
  if (!m) return nullptr;
  auto* self = from_ctx(ctx);
  auto it = self->module_mock_handles.find(module_name);
  if (it == self->module_mock_handles.end()) return m;
  self->mock_module_names[m] = module_name;
  JSValueConst obj = self->get_retained(it->second);
  JSPropertyEnum* props = nullptr;
  uint32_t count = 0;
  if (JS_GetOwnPropertyNames(ctx, &props, &count, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) ==
      0) {
    for (uint32_t i = 0; i < count; ++i) {
      const char* key = JS_AtomToCString(ctx, props[i].atom);
      if (key) JS_AddModuleExport(ctx, m, key);
      JS_FreeCString(ctx, key);
      JS_FreeAtom(ctx, props[i].atom);
    }
    js_free(ctx, props);
  }
  return m;
}

int JsRuntime::Impl::init_mod_mock(JSContext* ctx, JSModuleDef* m) {
  auto* self = from_ctx(ctx);
  auto it = self->mock_module_names.find(m);
  if (it == self->mock_module_names.end()) return -1;
  auto mit = self->module_mock_handles.find(it->second);
  if (mit == self->module_mock_handles.end()) return -1;
  JSValueConst obj = self->get_retained(mit->second);
  JSPropertyEnum* props = nullptr;
  uint32_t count = 0;
  if (JS_GetOwnPropertyNames(ctx, &props, &count, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) !=
      0) {
    return -1;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const char* key = JS_AtomToCString(ctx, props[i].atom);
    JSValue v = JS_GetProperty(ctx, obj, props[i].atom);
    if (key)
      JS_SetModuleExport(ctx, m, key, v);
    else
      JS_FreeValue(ctx, v);
    JS_FreeCString(ctx, key);
    JS_FreeAtom(ctx, props[i].atom);
  }
  js_free(ctx, props);
  return 0;
}

void JsRuntime::Impl::call_test_http_handler(uint64_t promise_id, const HttpRequest& req) {
  JSValueConst fn = get_retained(test_http_handler);
  JSValue req_obj =
      detail::native_value_to_js(ctx, NativeValue::Object{{"url", req.url},
                                                          {"method", req.method},
                                                          {"headers",
                                                           [&]() {
                                                             NativeValue::Object h;
                                                             for (const auto& [k, v] : req.headers)
                                                               h[k] = v;
                                                             return NativeValue(h);
                                                           }()},
                                                          {"body", req.body}});
  JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, &req_obj);
  JS_FreeValue(ctx, req_obj);
  if (JS_IsException(ret)) {
    fetch_end_internal(promise_id, format_js_exception(ctx));
    return;
  }
  NativeValue nv = detail::js_to_native_value(ctx, ret);
  JS_FreeValue(ctx, ret);
  HttpResponse resp;
  if (nv.is_object()) {
    const auto& o = nv.as_object();
    auto st = o.find("status");
    resp.status = st != o.end() ? static_cast<int>(st->second.as_number(200)) : 200;
    resp.ok = resp.status >= 200 && resp.status < 300;
    resp.status_text = resp.ok ? "OK" : "Mock Error";
    auto bd = o.find("body");
    if (bd != o.end()) resp.body = bd->second.as_string();
    auto hd = o.find("headers");
    if (hd != o.end()) {
      for (const auto& [k, v] : hd->second.as_object())
        resp.headers[k] = v.as_string();
    }
  }
  settle_fetch_internal(promise_id, resp);
}

void JsRuntime::Impl::call_test_ws_handler(std::string_view method, uint64_t ws_id,
                                           const NativeValue& payload) {
  JSValueConst obj = get_retained(test_ws_handler);
  JSValue fn = JS_GetPropertyStr(ctx, obj, std::string(method).c_str());
  if (JS_IsFunction(ctx, fn)) {
    JSValue arg = detail::native_value_to_js(
        ctx, NativeValue::Object{{"wsId", static_cast<double>(ws_id)}, {"payload", payload}});
    JSValue ret = JS_Call(ctx, fn, obj, 1, &arg);
    if (JS_IsException(ret)) report_error(format_js_exception(ctx));
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, arg);
  }
  JS_FreeValue(ctx, fn);
}

JSModuleDef* JsRuntime::Impl::create_testing_module(JSContext* ctx, const char* module_name) {
  JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_testing);
  if (!m) return nullptr;
  for (const char* exp : {"test",
                          "it",
                          "describe",
                          "beforeEach",
                          "afterEach",
                          "expect",
                          "render",
                          "screen",
                          "press",
                          "typeText",
                          "keyDown",
                          "keyUp",
                          "scroll",
                          "advanceTime",
                          "flush",
                          "cleanup",
                          "setColorScheme",
                          "setClipboardText",
                          "emitHostEvent",
                          "emitWsEvent",
                          "setHttpHandler",
                          "setWsHandler",
                          "mock"}) {
    JS_AddModuleExport(ctx, m, exp);
  }
  return m;
}

int JsRuntime::Impl::init_mod_testing(JSContext* ctx, JSModuleDef* m) {
  JSValue global = JS_GetGlobalObject(ctx);
  JS_SetPropertyStr(ctx, global, "__CPPSH_TEST__", JS_NewBool(ctx, true));
  JS_FreeValue(ctx, global);
  JS_SetModuleExport(ctx, m, "test", JS_NewCFunction(ctx, &js_test_register, "test", 2));
  JS_SetModuleExport(ctx, m, "it", JS_NewCFunction(ctx, &js_test_register, "it", 2));
  JS_SetModuleExport(ctx, m, "describe", JS_NewCFunction(ctx, &js_describe, "describe", 2));
  JS_SetModuleExport(ctx, m, "beforeEach", JS_NewCFunction(ctx, &js_before_each, "beforeEach", 1));
  JS_SetModuleExport(ctx, m, "afterEach", JS_NewCFunction(ctx, &js_after_each, "afterEach", 1));
  JS_SetModuleExport(ctx, m, "expect", JS_NewCFunction(ctx, &js_expect, "expect", 1));
  JS_SetModuleExport(ctx, m, "render", JS_NewCFunction(ctx, &js_render, "render", 2));
  JSValue screen = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, screen, "getByTestId",
                    JS_NewCFunctionMagic(ctx, &js_screen_query, "getByTestId", 1,
                                         JS_CFUNC_generic_magic, kQueryByTestId));
  JS_SetPropertyStr(ctx, screen, "getByText",
                    JS_NewCFunctionMagic(ctx, &js_screen_query, "getByText", 1,
                                         JS_CFUNC_generic_magic, kQueryByText));
  JS_SetPropertyStr(ctx, screen, "getByPlaceholder",
                    JS_NewCFunctionMagic(ctx, &js_screen_query, "getByPlaceholder", 1,
                                         JS_CFUNC_generic_magic, kQueryByPlaceholder));
  JS_SetPropertyStr(
      ctx, screen, "queryByTestId",
      JS_NewCFunctionMagic(ctx, &js_screen_query, "queryByTestId", 1, JS_CFUNC_generic_magic,
                           kQueryByTestId + kQueryOptionalFlag));
  JS_SetPropertyStr(
      ctx, screen, "queryByText",
      JS_NewCFunctionMagic(ctx, &js_screen_query, "queryByText", 1, JS_CFUNC_generic_magic,
                           kQueryByText + kQueryOptionalFlag));
  JS_SetPropertyStr(
      ctx, screen, "queryByPlaceholder",
      JS_NewCFunctionMagic(ctx, &js_screen_query, "queryByPlaceholder", 1, JS_CFUNC_generic_magic,
                           kQueryByPlaceholder + kQueryOptionalFlag));
  JS_SetPropertyStr(ctx, screen, "tree", JS_NewCFunction(ctx, &js_screen_tree, "tree", 0));
  JS_SetModuleExport(ctx, m, "screen", screen);
  JS_SetModuleExport(ctx, m, "press",
                     JS_NewCFunctionMagic(ctx, &js_event_action, "press", 1, JS_CFUNC_generic_magic,
                                          kActionPress));
  JS_SetModuleExport(ctx, m, "typeText",
                     JS_NewCFunctionMagic(ctx, &js_event_action, "typeText", 2,
                                          JS_CFUNC_generic_magic, kActionTypeText));
  JS_SetModuleExport(ctx, m, "keyDown",
                     JS_NewCFunctionMagic(ctx, &js_event_action, "keyDown", 3,
                                          JS_CFUNC_generic_magic, kActionKeyDown));
  JS_SetModuleExport(ctx, m, "keyUp",
                     JS_NewCFunctionMagic(ctx, &js_event_action, "keyUp", 3, JS_CFUNC_generic_magic,
                                          kActionKeyUp));
  JS_SetModuleExport(ctx, m, "scroll",
                     JS_NewCFunctionMagic(ctx, &js_event_action, "scroll", 3,
                                          JS_CFUNC_generic_magic, kActionScroll));
  JS_SetModuleExport(ctx, m, "advanceTime",
                     JS_NewCFunctionMagic(ctx, &js_simple_action, "advanceTime", 1,
                                          JS_CFUNC_generic_magic, kActionAdvanceTime));
  JS_SetModuleExport(ctx, m, "setColorScheme",
                     JS_NewCFunctionMagic(ctx, &js_simple_action, "setColorScheme", 1,
                                          JS_CFUNC_generic_magic, kActionSetColorScheme));
  JS_SetModuleExport(ctx, m, "setClipboardText",
                     JS_NewCFunctionMagic(ctx, &js_simple_action, "setClipboardText", 1,
                                          JS_CFUNC_generic_magic, kActionSetClipboardText));
  JS_SetModuleExport(ctx, m, "emitHostEvent",
                     JS_NewCFunctionMagic(ctx, &js_simple_action, "emitHostEvent", 3,
                                          JS_CFUNC_generic_magic, kActionEmitHostEvent));
  JS_SetModuleExport(ctx, m, "emitWsEvent",
                     JS_NewCFunctionMagic(ctx, &js_simple_action, "emitWsEvent", 2,
                                          JS_CFUNC_generic_magic, kActionEmitWsEvent));
  JS_SetModuleExport(ctx, m, "flush",
                     JS_NewCFunctionMagic(ctx, &js_simple_action, "flush", 0,
                                          JS_CFUNC_generic_magic, kActionFlush));
  JS_SetModuleExport(ctx, m, "cleanup", JS_NewCFunction(ctx, &js_test_cleanup, "cleanup", 0));
  JS_SetModuleExport(ctx, m, "setHttpHandler",
                     JS_NewCFunction(ctx, &js_set_http_handler, "setHttpHandler", 1));
  JS_SetModuleExport(ctx, m, "setWsHandler",
                     JS_NewCFunction(ctx, &js_set_ws_handler, "setWsHandler", 1));
  JSValue mock = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, mock, "module", JS_NewCFunction(ctx, &js_mock_module, "module", 2));
  JS_SetModuleExport(ctx, m, "mock", mock);
  return 0;
}

TestRunSummary JsRuntime::Impl::run_registered_tests() {
  std::ostringstream out;
  TestRunSummary summary;
  int& passed = summary.passed;
  int& failed = summary.failed;
  out << "[";
  bool first = true;
  for (const auto& tc : registered_tests) {
    auto t0 = std::chrono::steady_clock::now();
    std::string error;
    auto run_hook = [&](uint32_t handle) -> bool {
      JSValue fn = get_retained(handle);
      JSValue res = JS_Call(ctx, fn, JS_UNDEFINED, 0, nullptr);
      if (JS_IsException(res)) {
        if (error.empty()) error = format_js_exception(ctx);
        return false;
      }
      bool ok = true;
      int spins = 0;
      for (;;) {
        JSContext* job_ctx = nullptr;
        int jr = 0;
        while ((jr = JS_ExecutePendingJob(rt, &job_ctx)) > 0) {
        }
        if (jr < 0) {
          if (error.empty()) error = format_js_exception(job_ctx ? job_ctx : ctx);
          ok = false;
          break;
        }
        if (!JS_IsPromise(res) || JS_PromiseState(ctx, res) != JS_PROMISE_PENDING) break;
        if (spins++ >= 64 || !services.flush_sync) break;
        // Drain background async completions without advancing the virtual clock.
        services.flush_sync();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      if (JS_PromiseState(ctx, res) == JS_PROMISE_REJECTED) {
        JSValue reason = JS_PromiseResult(ctx, res);
        if (error.empty()) error = js_to_std_string(ctx, reason);
        JS_FreeValue(ctx, reason);
        ok = false;
      } else if (JS_PromiseState(ctx, res) == JS_PROMISE_PENDING) {
        if (error.empty()) error = "Async test did not settle (did you await advanceTime?)";
        ok = false;
      }
      JS_FreeValue(ctx, res);
      return ok;
    };

    auto suite_matches = [&](const std::string& scope) {
      return scope.empty() || tc.suite == scope || tc.suite.starts_with(scope + " > ");
    };
    bool ok = true;
    for (const auto& hook : before_each_hooks) {
      if (suite_matches(hook.suite)) {
        if (!run_hook(hook.fn_handle)) {
          ok = false;
          break;
        }
      }
    }
    if (ok) ok = run_hook(tc.fn_handle);
    for (const auto& hook : after_each_hooks) {
      if (suite_matches(hook.suite)) {
        if (!run_hook(hook.fn_handle)) ok = false;
      }
    }

    // Isolate subsequent tests: unmount root, flush, and reset per-test handlers.
    // Module mocks persist for the file (matching `bun:test` semantics).
    unmount_root(ctx, this);
    if (test_http_handler) {
      release(test_http_handler);
      test_http_handler = 0;
    }
    if (test_ws_handler) {
      release(test_ws_handler);
      test_ws_handler = 0;
    }
    if (services.test_action) services.test_action(NativeValue::Object{{"op", "resetTestState"}});

    double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (ok)
      ++passed;
    else
      ++failed;
    if (!first) out << ",";
    first = false;
    out << "{\"suite\":\"" << json_escape(tc.suite) << "\",\"name\":\"" << json_escape(tc.name)
        << "\",\"ok\":" << (ok ? "true" : "false") << ",\"ms\":" << ms << ",\"error\":\""
        << json_escape(error) << "\"}";
  }
  out << "]";
  summary.json = out.str();
  return summary;
}

void JsRuntime::Impl::clear_test_driver_state() {
  clear_module_mocks();
  if (test_http_handler) {
    release(test_http_handler);
    test_http_handler = 0;
  }
  if (test_ws_handler) {
    release(test_ws_handler);
    test_ws_handler = 0;
  }
  for (auto& tc : registered_tests)
    release(tc.fn_handle);
  for (auto& h : before_each_hooks)
    release(h.fn_handle);
  for (auto& h : after_each_hooks)
    release(h.fn_handle);
  registered_tests.clear();
  before_each_hooks.clear();
  after_each_hooks.clear();
  test_id_index.clear();
  node_test_ids.clear();
}

}  // namespace cppsh
