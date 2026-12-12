#include "runtime_impl.hpp"

#include <cstring>

namespace cppsh {

namespace {

constexpr uint8_t kWsConnecting = 0;
constexpr uint8_t kWsOpen = 1;
constexpr uint8_t kWsClosing = 2;
constexpr uint8_t kWsClosed = 3;

int event_type_slot(std::string_view type) noexcept {
  if (type == "open") return 0;
  if (type == "message") return 1;
  if (type == "error") return 2;
  if (type == "close") return 3;
  return -1;
}

void parse_protocols(JSContext* ctx, JSValueConst val, std::vector<std::string>& out) {
  if (JS_IsString(val)) {
    std::string p = js_to_std_string(ctx, val);
    if (!p.empty()) out.push_back(std::move(p));
    return;
  }
  if (JS_IsArray(val)) {
    JSValue len_v = JS_GetPropertyStr(ctx, val, "length");
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, len_v);
    JS_FreeValue(ctx, len_v);
    for (uint32_t i = 0; i < len; ++i) {
      JSValue item = JS_GetPropertyUint32(ctx, val, i);
      if (!JS_IsUndefined(item) && !JS_IsNull(item)) {
        std::string p = js_to_std_string(ctx, item);
        if (!p.empty()) out.push_back(std::move(p));
      }
      JS_FreeValue(ctx, item);
    }
  }
}

void parse_ws_options(JSContext* ctx, JSValueConst opts, WsConnectRequest& req) {
  if (!JS_IsObject(opts) || JS_IsNull(opts)) return;

  JSValue usp = JS_GetPropertyStr(ctx, opts, "unixSocketPath");
  if (JS_IsString(usp)) {
    std::string s = js_to_std_string(ctx, usp);
    if (!s.empty()) req.unix_socket_path = std::move(s);
  }
  JS_FreeValue(ctx, usp);

  JSValue protos = JS_GetPropertyStr(ctx, opts, "protocols");
  if (!JS_IsUndefined(protos) && !JS_IsNull(protos)) {
    parse_protocols(ctx, protos, req.protocols);
  }
  JS_FreeValue(ctx, protos);

  JSValue hdrs = JS_GetPropertyStr(ctx, opts, "headers");
  if (JS_IsObject(hdrs) && !JS_IsNull(hdrs)) {
    JSPropertyEnum* props = nullptr;
    uint32_t cnt = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &cnt, hdrs, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) ==
        0) {
      for (uint32_t i = 0; i < cnt; ++i) {
        const char* k = JS_AtomToCString(ctx, props[i].atom);
        JSValue v = JS_GetProperty(ctx, hdrs, props[i].atom);
        if (k && !JS_IsUndefined(v) && !JS_IsNull(v)) {
          req.headers[k] = js_to_std_string(ctx, v);
        }
        JS_FreeCString(ctx, k);
        JS_FreeValue(ctx, v);
        JS_FreeAtom(ctx, props[i].atom);
      }
      js_free(ctx, props);
    }
  }
  JS_FreeValue(ctx, hdrs);
}

void define_getset(JSContext* ctx,
                   JSValue obj,
                   const char* name,
                   JSCFunction* getter,
                   JSCFunction* setter = nullptr) {
  JSAtom atom = JS_NewAtom(ctx, name);
  JSValue get_fn = getter ? JS_NewCFunction(ctx, getter, name, 0) : JS_UNDEFINED;
  JSValue set_fn = setter ? JS_NewCFunction(ctx, setter, name, 1) : JS_UNDEFINED;
  JS_DefinePropertyGetSet(ctx, obj, atom, get_fn, set_fn, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
  JS_FreeAtom(ctx, atom);
}

void define_ws_constants(JSContext* ctx, JSValue target) {
  constexpr int kConstFlags = JS_PROP_ENUMERABLE;
  JS_DefinePropertyValueStr(ctx, target, "CONNECTING", JS_NewInt32(ctx, kWsConnecting), kConstFlags);
  JS_DefinePropertyValueStr(ctx, target, "OPEN", JS_NewInt32(ctx, kWsOpen), kConstFlags);
  JS_DefinePropertyValueStr(ctx, target, "CLOSING", JS_NewInt32(ctx, kWsClosing), kConstFlags);
  JS_DefinePropertyValueStr(ctx, target, "CLOSED", JS_NewInt32(ctx, kWsClosed), kConstFlags);
}

}  // namespace

struct JsRuntime::Impl::WsOps {
  static WebSocketState* unwrap(JSContext* ctx, JSValueConst this_val) {
    auto* self = Impl::from_ctx(ctx);
    if (!self || !JS_IsObject(this_val)) return nullptr;
    void* opaque = JS_GetOpaque(this_val, self->ws_class_id);
    if (!opaque) return nullptr;
    uint64_t id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(opaque));
    auto it = self->websockets.find(id);
    if (it == self->websockets.end()) return nullptr;
    return it->second.get();
  }

  static void release_handles(Impl& impl, WebSocketState& st) {
    // Extract all handles and zero fields on `st` BEFORE calling impl.release(),
    // because releasing `self_handle` (or a closure capturing `ws`) may synchronously
    // drop the QuickJS refcount to 0 and invoke ws_finalizer(), freeing `st`.
    uint32_t self_h = std::exchange(st.self_handle, 0);
    uint32_t onopen_h = std::exchange(st.onopen_handle, 0);
    uint32_t onmsg_h = std::exchange(st.onmessage_handle, 0);
    uint32_t onerr_h = std::exchange(st.onerror_handle, 0);
    uint32_t oncls_h = std::exchange(st.onclose_handle, 0);
    std::vector<uint32_t> listener_handles;
    for (auto& vec : st.listeners) {
      listener_handles.insert(listener_handles.end(), vec.begin(), vec.end());
      vec.clear();
    }

    impl.release(onopen_h);
    impl.release(onmsg_h);
    impl.release(onerr_h);
    impl.release(oncls_h);
    for (uint32_t& h : listener_handles) {
      impl.release(h);
    }
    impl.release(self_h);
  }

  static uint32_t& handler_slot(WebSocketState& st, int slot) noexcept {
    switch (slot) {
      case 0:
        return st.onopen_handle;
      case 1:
        return st.onmessage_handle;
      case 2:
        return st.onerror_handle;
      default:
        return st.onclose_handle;
    }
  }

  static JSValue ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv) {
    auto* self = Impl::from_ctx(ctx);
    if (!self) return JS_ThrowInternalError(ctx, "JsRuntime unavailable");
    if (JS_IsUndefined(new_target)) {
      return JS_ThrowTypeError(ctx, "WebSocket constructor requires 'new'");
    }
    if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0])) {
      return JS_ThrowTypeError(ctx, "WebSocket requires a URL string");
    }

    std::string raw_url = js_to_std_string(ctx, argv[0]);
    WsConnectRequest req;

    constexpr std::string_view kWsUnixPrefix = "ws+unix://";
    if (raw_url.starts_with(kWsUnixPrefix)) {
      std::string_view rest(raw_url);
      rest.remove_prefix(kWsUnixPrefix.size());
      std::string_view sock_path = rest;
      std::string http_path = "/";
      if (auto colon = rest.find(':'); colon != std::string_view::npos) {
        sock_path = rest.substr(0, colon);
        std::string_view p = rest.substr(colon + 1);
        if (!p.empty()) {
          http_path = (p.front() == '/') ? std::string(p) : ("/" + std::string(p));
        }
      }
      if (sock_path.empty()) {
        return JS_ThrowSyntaxError(ctx, "ws+unix:// URL requires a socket path");
      }
      req.unix_socket_path = std::string(sock_path);
      req.url = "ws://localhost" + http_path;
    } else if (raw_url.starts_with("ws://") || raw_url.starts_with("wss://")) {
      req.url = raw_url;
    } else {
      return JS_ThrowSyntaxError(
          ctx, "WebSocket URL must start with ws://, wss://, or ws+unix://");
    }

    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
      if (JS_IsString(argv[1]) || JS_IsArray(argv[1])) {
        parse_protocols(ctx, argv[1], req.protocols);
      } else if (JS_IsObject(argv[1])) {
        parse_ws_options(ctx, argv[1], req);
      }
    }
    if (argc >= 3 && JS_IsObject(argv[2]) && !JS_IsNull(argv[2])) {
      parse_ws_options(ctx, argv[2], req);
    }

    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto)) return JS_EXCEPTION;
    if (!JS_IsObject(proto)) {
      JS_FreeValue(ctx, proto);
      proto = JS_GetClassProto(ctx, self->ws_class_id);
    }

    JSValue obj = JS_NewObjectProtoClass(ctx, proto, self->ws_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;

    uint64_t ws_id = self->next_ws_id++;
    JS_SetOpaque(obj, reinterpret_cast<void*>(static_cast<uintptr_t>(ws_id)));

    auto st = std::make_unique<WebSocketState>();
    st->id = ws_id;
    st->url = std::move(raw_url);
    st->ready_state = kWsConnecting;
    st->self_handle = self->retain(obj);
    self->websockets[ws_id] = std::move(st);

    if (self->services.ws_connect) {
      self->services.ws_connect(ws_id, std::move(req));
    }
    return obj;
  }

  static JSValue get_ready_state(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* st = unwrap(ctx, this_val);
    if (!st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    return JS_NewInt32(ctx, st->ready_state);
  }

  static JSValue get_url(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* st = unwrap(ctx, this_val);
    if (!st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    return JS_NewStringLen(ctx, st->url.data(), st->url.size());
  }

  static JSValue get_protocol(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* st = unwrap(ctx, this_val);
    if (!st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    return JS_NewStringLen(ctx, st->protocol.data(), st->protocol.size());
  }

  static JSValue get_extensions(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* st = unwrap(ctx, this_val);
    if (!st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    return JS_NewStringLen(ctx, st->extensions.data(), st->extensions.size());
  }

  static JSValue get_buffered_amount(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* st = unwrap(ctx, this_val);
    if (!st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    return JS_NewInt32(ctx, 0);
  }

  static JSValue get_binary_type(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* st = unwrap(ctx, this_val);
    if (!st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    return JS_NewString(ctx, st->binary_as_uint8array ? "uint8array" : "arraybuffer");
  }

  static JSValue set_binary_type(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* st = unwrap(ctx, this_val);
    if (!st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    if (argc < 1) return JS_UNDEFINED;
    std::string s = js_to_std_string(ctx, argv[0]);
    if (s == "arraybuffer") {
      st->binary_as_uint8array = false;
    } else if (s == "uint8array") {
      st->binary_as_uint8array = true;
    }
    return JS_UNDEFINED;
  }

  static JSValue get_handler(JSContext* ctx, JSValueConst this_val, int, JSValueConst*, int magic) {
    auto* self = Impl::from_ctx(ctx);
    auto* st = unwrap(ctx, this_val);
    if (!self || !st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    uint32_t h = handler_slot(*st, magic);
    if (h == 0) return JS_NULL;
    return JS_DupValue(ctx, self->get_retained(h));
  }

  static JSValue set_handler(JSContext* ctx,
                             JSValueConst this_val,
                             int argc,
                             JSValueConst* argv,
                             int magic) {
    auto* self = Impl::from_ctx(ctx);
    auto* st = unwrap(ctx, this_val);
    if (!self || !st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    uint32_t& h = handler_slot(*st, magic);
    if (st->ready_state == kWsClosed || argc < 1) {
      self->release(h);
      return JS_UNDEFINED;
    }
    if (JS_IsFunction(ctx, argv[0])) {
      self->set_retained(h, argv[0]);
    } else {
      self->release(h);
    }
    return JS_UNDEFINED;
  }

  static JSValue send(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* self = Impl::from_ctx(ctx);
    auto* st = unwrap(ctx, this_val);
    if (!self || !st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");

    if (st->ready_state == kWsConnecting) {
      JSValue err = JS_NewError(ctx);
      JS_SetPropertyStr(ctx, err, "name", JS_NewString(ctx, "InvalidStateError"));
      JS_SetPropertyStr(
          ctx, err, "message", JS_NewString(ctx, "WebSocket is still in CONNECTING state"));
      return JS_Throw(ctx, err);
    }
    if (st->ready_state >= kWsClosing) {
      return JS_UNDEFINED;
    }
    if (argc < 1) {
      return JS_ThrowTypeError(ctx, "WebSocket.send requires 1 argument");
    }

    WsFrame frame;
    JSValueConst arg = argv[0];
    if (JS_IsString(arg)) {
      size_t len = 0;
      const char* s = JS_ToCStringLen(ctx, &len, arg);
      if (!s) return JS_EXCEPTION;
      frame.is_binary = false;
      frame.data.assign(
          reinterpret_cast<const uint8_t*>(s), reinterpret_cast<const uint8_t*>(s) + len);
      JS_FreeCString(ctx, s);
    } else if (JS_IsArrayBuffer(arg)) {
      size_t len = 0;
      uint8_t* ptr = JS_GetArrayBuffer(ctx, &len, arg);
      if (!ptr && len > 0) return JS_EXCEPTION;
      frame.is_binary = true;
      if (len > 0) frame.data.assign(ptr, ptr + len);
    } else if (JS_IsObject(arg)) {
      size_t byte_offset = 0;
      size_t byte_len = 0;
      size_t elem_size = 0;
      JSValue ab = JS_GetTypedArrayBuffer(ctx, arg, &byte_offset, &byte_len, &elem_size);
      if (!JS_IsException(ab)) {
        size_t ab_len = 0;
        uint8_t* ab_ptr = JS_GetArrayBuffer(ctx, &ab_len, ab);
        if (ab_ptr && byte_offset + byte_len <= ab_len) {
          frame.is_binary = true;
          if (byte_len > 0) {
            frame.data.assign(ab_ptr + byte_offset, ab_ptr + byte_offset + byte_len);
          }
        }
        JS_FreeValue(ctx, ab);
      } else {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        std::string s = js_to_std_string(ctx, arg);
        frame.is_binary = false;
        frame.data.assign(s.begin(), s.end());
      }
    } else {
      std::string s = js_to_std_string(ctx, arg);
      frame.is_binary = false;
      frame.data.assign(s.begin(), s.end());
    }

    if (self->services.ws_send) {
      self->services.ws_send(st->id, std::move(frame));
    }
    return JS_UNDEFINED;
  }

  static JSValue close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    auto* self = Impl::from_ctx(ctx);
    auto* st = unwrap(ctx, this_val);
    if (!self || !st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");

    uint16_t code = 0;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
      int32_t c = 0;
      if (JS_ToInt32(ctx, &c, argv[0]) < 0) return JS_EXCEPTION;
      if (c != 1000 && (c < 3000 || c > 4999)) {
        return JS_ThrowRangeError(
            ctx, "WebSocket close code must be 1000 or in the range 3000-4999 (got %d)", c);
      }
      code = static_cast<uint16_t>(c);
    }

    std::string reason;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
      reason = js_to_std_string(ctx, argv[1]);
      if (reason.size() > 123) {
        return JS_ThrowSyntaxError(ctx, "WebSocket close reason must not exceed 123 UTF-8 bytes");
      }
      if (code == 0) code = 1000;
    }

    if (st->ready_state >= kWsClosing) {
      return JS_UNDEFINED;
    }

    st->ready_state = kWsClosing;
    if (self->services.ws_close) {
      self->services.ws_close(st->id, code, std::move(reason));
    }
    return JS_UNDEFINED;
  }

  static JSValue add_event_listener(JSContext* ctx,
                                    JSValueConst this_val,
                                    int argc,
                                    JSValueConst* argv) {
    auto* self = Impl::from_ctx(ctx);
    auto* st = unwrap(ctx, this_val);
    if (!self || !st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    if (argc < 2 || !JS_IsFunction(ctx, argv[1]) || st->ready_state == kWsClosed) {
      return JS_UNDEFINED;
    }
    int slot = event_type_slot(js_to_std_string(ctx, argv[0]));
    if (slot < 0) return JS_UNDEFINED;

    auto& vec = st->listeners[slot];
    for (uint32_t h : vec) {
      if (js_strict_equal(ctx, self->get_retained(h), argv[1])) {
        return JS_UNDEFINED;
      }
    }
    vec.push_back(self->retain(argv[1]));
    return JS_UNDEFINED;
  }

  static JSValue remove_event_listener(JSContext* ctx,
                                       JSValueConst this_val,
                                       int argc,
                                       JSValueConst* argv) {
    auto* self = Impl::from_ctx(ctx);
    auto* st = unwrap(ctx, this_val);
    if (!self || !st) return JS_ThrowTypeError(ctx, "Invalid WebSocket receiver");
    if (argc < 2 || !JS_IsFunction(ctx, argv[1])) return JS_UNDEFINED;
    int slot = event_type_slot(js_to_std_string(ctx, argv[0]));
    if (slot < 0) return JS_UNDEFINED;

    auto& vec = st->listeners[slot];
    for (auto it = vec.begin(); it != vec.end(); ++it) {
      if (js_strict_equal(ctx, self->get_retained(*it), argv[1])) {
        uint32_t h = *it;
        vec.erase(it);
        self->release(h);
        break;
      }
    }
    return JS_UNDEFINED;
  }

  static void define_handler(JSContext* ctx, JSValue obj, const char* name, int magic) {
    JSAtom atom = JS_NewAtom(ctx, name);
    JSValue get_fn =
        JS_NewCFunctionMagic(ctx, &WsOps::get_handler, name, 0, JS_CFUNC_generic_magic, magic);
    JSValue set_fn =
        JS_NewCFunctionMagic(ctx, &WsOps::set_handler, name, 1, JS_CFUNC_generic_magic, magic);
    JS_DefinePropertyGetSet(
        ctx, obj, atom, get_fn, set_fn, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom);
  }
};

void JsRuntime::Impl::ws_finalizer(JSRuntime* rt, JSValue val) {
  auto* self = static_cast<Impl*>(JS_GetRuntimeOpaque(rt));
  if (!self) return;
  void* opaque = JS_GetOpaque(val, self->ws_class_id);
  if (!opaque) return;
  uint64_t id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(opaque));
  self->websockets.erase(id);
}

void JsRuntime::Impl::init_websocket_global(JSValue global) {
  JS_NewClassID(rt, &ws_class_id);
  JSClassDef def{};
  def.class_name = "WebSocket";
  def.finalizer = &Impl::ws_finalizer;
  JS_NewClass(rt, ws_class_id, &def);

  JSValue proto = JS_NewObject(ctx);
  define_ws_constants(ctx, proto);
  define_getset(ctx, proto, "readyState", &WsOps::get_ready_state);
  define_getset(ctx, proto, "url", &WsOps::get_url);
  define_getset(ctx, proto, "protocol", &WsOps::get_protocol);
  define_getset(ctx, proto, "extensions", &WsOps::get_extensions);
  define_getset(ctx, proto, "bufferedAmount", &WsOps::get_buffered_amount);
  define_getset(ctx, proto, "binaryType", &WsOps::get_binary_type, &WsOps::set_binary_type);
  WsOps::define_handler(ctx, proto, "onopen", 0);
  WsOps::define_handler(ctx, proto, "onmessage", 1);
  WsOps::define_handler(ctx, proto, "onerror", 2);
  WsOps::define_handler(ctx, proto, "onclose", 3);

  JS_DefinePropertyValueStr(
      ctx, proto, "send", JS_NewCFunction(ctx, &WsOps::send, "send", 1), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, proto, "close", JS_NewCFunction(ctx, &WsOps::close, "close", 2), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      proto,
      "addEventListener",
      JS_NewCFunction(ctx, &WsOps::add_event_listener, "addEventListener", 2),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      proto,
      "removeEventListener",
      JS_NewCFunction(ctx, &WsOps::remove_event_listener, "removeEventListener", 2),
      JS_PROP_C_W_E);

  JSValue ctor = JS_NewCFunction2(ctx, &WsOps::ctor, "WebSocket", 1, JS_CFUNC_constructor, 0);
  define_ws_constants(ctx, ctor);
  JS_SetConstructor(ctx, ctor, proto);
  JS_SetClassProto(ctx, ws_class_id, proto);

  JS_DefinePropertyValueStr(ctx, global, "WebSocket", ctor, JS_PROP_C_W_E);
}

void JsRuntime::Impl::cleanup_websockets() {
  // Move out before releasing handles so synchronous ws_finalizer() cannot mutate during iteration.
  auto local = std::move(websockets);
  websockets.clear();
  for (auto& [_, st] : local) {
    if (st) WsOps::release_handles(*this, *st);
  }
}

JsEvalResult JsRuntime::Impl::dispatch_ws_event_internal(const WsEvent& event) {
  auto it = websockets.find(event.ws_id);
  if (it == websockets.end() || !it->second) return JsEvalResult{true, {}};
  auto* st = it->second.get();
  if (st->ready_state == kWsClosed) return JsEvalResult{true, {}};

  int slot = -1;
  switch (event.kind) {
    case WsEvent::Kind::Open:
      if (st->ready_state != kWsConnecting) return JsEvalResult{true, {}};
      st->ready_state = kWsOpen;
      st->protocol = event.protocol;
      slot = 0;
      break;
    case WsEvent::Kind::Message:
      if (st->ready_state != kWsOpen) return JsEvalResult{true, {}};
      slot = 1;
      break;
    case WsEvent::Kind::Error:
      slot = 2;
      break;
    case WsEvent::Kind::Close:
      st->ready_state = kWsClosed;
      slot = 3;
      break;
  }

  JSValue target_dup = JS_DupValue(ctx, get_retained(st->self_handle));
  JSValue ev = JS_NewObject(ctx);
  switch (event.kind) {
    case WsEvent::Kind::Open:
      JS_DefinePropertyValueStr(ctx, ev, "type", JS_NewString(ctx, "open"), JS_PROP_C_W_E);
      break;
    case WsEvent::Kind::Message: {
      JS_DefinePropertyValueStr(ctx, ev, "type", JS_NewString(ctx, "message"), JS_PROP_C_W_E);
      JSValue data_val = JS_UNDEFINED;
      if (event.is_binary) {
        if (st->binary_as_uint8array) {
          data_val = JS_NewUint8ArrayCopy(ctx, event.payload.data(), event.payload.size());
        } else {
          data_val = JS_NewArrayBufferCopy(ctx, event.payload.data(), event.payload.size());
        }
      } else {
        data_val = JS_NewStringLen(
            ctx, reinterpret_cast<const char*>(event.payload.data()), event.payload.size());
      }
      JS_DefinePropertyValueStr(ctx, ev, "data", data_val, JS_PROP_C_W_E);
      break;
    }
    case WsEvent::Kind::Error:
      JS_DefinePropertyValueStr(ctx, ev, "type", JS_NewString(ctx, "error"), JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(
          ctx,
          ev,
          "message",
          JS_NewStringLen(ctx, event.error.data(), event.error.size()),
          JS_PROP_C_W_E);
      break;
    case WsEvent::Kind::Close:
      JS_DefinePropertyValueStr(ctx, ev, "type", JS_NewString(ctx, "close"), JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(ctx, ev, "code", JS_NewInt32(ctx, event.close_code), JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(
          ctx,
          ev,
          "reason",
          JS_NewStringLen(ctx, event.close_reason.data(), event.close_reason.size()),
          JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(
          ctx, ev, "wasClean", JS_NewBool(ctx, event.was_clean ? 1 : 0), JS_PROP_C_W_E);
      break;
  }
  JS_DefinePropertyValueStr(ctx, ev, "target", JS_DupValue(ctx, target_dup), JS_PROP_C_W_E);

  // Snapshot callbacks before invoking so mutation during dispatch is safe.
  std::vector<JSValue> cbs;
  if (uint32_t h = WsOps::handler_slot(*st, slot); h != 0) {
    JSValueConst fn = get_retained(h);
    if (JS_IsFunction(ctx, fn)) cbs.push_back(JS_DupValue(ctx, fn));
  }
  for (uint32_t h : st->listeners[slot]) {
    JSValueConst fn = get_retained(h);
    if (JS_IsFunction(ctx, fn)) cbs.push_back(JS_DupValue(ctx, fn));
  }

  JsEvalResult eval_res{true, {}};
  graph.batch([&]() {
    for (JSValue fn : cbs) {
      JSValue r = JS_Call(ctx, fn, target_dup, 1, &ev);
      if (JS_IsException(r)) {
        if (eval_res.ok) {
          eval_res = JsEvalResult{false, format_js_exception(ctx)};
        } else {
          JSValue ignored = JS_GetException(ctx);
          JS_FreeValue(ctx, ignored);
        }
      } else {
        JS_FreeValue(ctx, r);
      }
    }
  });

  for (JSValue fn : cbs) {
    JS_FreeValue(ctx, fn);
  }
  JS_FreeValue(ctx, ev);
  JS_FreeValue(ctx, target_dup);

  if (event.kind == WsEvent::Kind::Close) {
    if (auto cit = websockets.find(event.ws_id); cit != websockets.end() && cit->second) {
      WsOps::release_handles(*this, *cit->second);
    }
  }

  return eval_res;
}

}  // namespace cppsh
