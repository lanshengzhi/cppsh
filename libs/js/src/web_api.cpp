#include "runtime_impl.hpp"

namespace cppsh {

// ---- Global console / timers / fetch / Clipboard / Storage ----
JSValue JsRuntime::Impl::js_console_log(JSContext* ctx,
                              JSValueConst /*this_val*/,
                              int argc,
                              JSValueConst* argv,
                              int magic) {
  auto* self = from_ctx(ctx);
  std::string line;
  for (int i = 0; i < argc; ++i) {
    if (i > 0) line += ' ';
    line += js_to_std_string(ctx, argv[i]);
  }
  const char* level = (magic == 2) ? "error" : (magic == 1 ? "warn" : "info");
  if (self && self->log_sink) {
    self->log_sink(level, line);
  } else {
    std::fprintf(magic == 2 ? stderr : stdout, "[%s] %s\n", level, line.c_str());
  }
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_set_timer(JSContext* ctx,
                            JSValueConst /*this_val*/,
                            int argc,
                            JSValueConst* argv,
                            int magic) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "timer expects a callback function");
  }
  double delay = 0.0;
  if (argc >= 2 && JS_IsNumber(argv[1])) {
    JS_ToFloat64(ctx, &delay, argv[1]);
  }
  uint64_t delay_ms = (delay > 0.0) ? static_cast<uint64_t>(delay) : 0;
  bool repeat = (magic == 1);
  uint32_t id = self->next_timer_id++;
  self->timers[id] = TimerEntry{self->retain(argv[0]), repeat};
  if (self->services.schedule_timer) {
    self->services.schedule_timer(id, delay_ms, repeat);
  }
  return JS_NewUint32(ctx, id);
}

JSValue JsRuntime::Impl::js_clear_timer(JSContext* ctx,
                              JSValueConst /*this_val*/,
                              int argc,
                              JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1) return JS_UNDEFINED;
  uint32_t id = 0;
  if (JS_ToUint32(ctx, &id, argv[0]) == 0) {
    if (auto it = self->timers.find(id); it != self->timers.end()) {
      uint32_t h = it->second.fn_handle;
      self->timers.erase(it);
      self->release(h);
    }
    if (self->services.cancel_timer) {
      self->services.cancel_timer(id);
    }
  }
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_fetch(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsString(argv[0])) {
    return JS_ThrowTypeError(ctx, "fetch expects a URL string");
  }
  HttpRequest req;
  req.url = js_to_std_string(ctx, argv[0]);
  if (argc >= 2 && JS_IsObject(argv[1]) && !JS_IsNull(argv[1])) {
    JSValue m = JS_GetPropertyStr(ctx, argv[1], "method");
    if (JS_IsString(m)) req.method = js_to_std_string(ctx, m);
    JS_FreeValue(ctx, m);

    JSValue b = JS_GetPropertyStr(ctx, argv[1], "body");
    if (JS_IsString(b)) req.body = js_to_std_string(ctx, b);
    JS_FreeValue(ctx, b);

    JSValue h = JS_GetPropertyStr(ctx, argv[1], "headers");
    if (JS_IsObject(h) && !JS_IsNull(h)) {
      JSPropertyEnum* props = nullptr;
      uint32_t cnt = 0;
      if (JS_GetOwnPropertyNames(ctx, &props, &cnt, h, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) ==
          0) {
        for (uint32_t i = 0; i < cnt; ++i) {
          const char* k = JS_AtomToCString(ctx, props[i].atom);
          JSValue v = JS_GetProperty(ctx, h, props[i].atom);
          if (k && !JS_IsUndefined(v)) {
            req.headers[k] = js_to_std_string(ctx, v);
          }
          JS_FreeCString(ctx, k);
          JS_FreeValue(ctx, v);
          JS_FreeAtom(ctx, props[i].atom);
        }
        js_free(ctx, props);
      }
    }
    JS_FreeValue(ctx, h);
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.start_fetch) {
    self->services.start_fetch(pid, std::move(req));
  } else {
    self->settle_promise_internal(pid, NativeAsyncResult::reject("fetch transport unavailable"));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_clipboard_write(JSContext* ctx,
                                  JSValueConst /*this_val*/,
                                  int argc,
                                  JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  std::string text = (argc > 0 && !JS_IsUndefined(argv[0])) ? js_to_std_string(ctx, argv[0]) : "";
  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;
  if (self->services.clipboard_write) {
    self->services.clipboard_write(pid, std::move(text));
  } else {
    self->settle_promise_internal(pid, NativeAsyncResult::resolve(NativeValue(nullptr)));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_clipboard_read(JSContext* ctx,
                                 JSValueConst /*this_val*/,
                                 int /*argc*/,
                                 JSValueConst* /*argv*/) {
  auto* self = from_ctx(ctx);
  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;
  if (self->services.clipboard_read) {
    self->services.clipboard_read(pid);
  } else {
    self->settle_promise_internal(pid, NativeAsyncResult::resolve(NativeValue("")));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_selection_get_text(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  auto* self = from_ctx(ctx);
  std::string text = self->services.get_selected_text ? self->services.get_selected_text() : "";
  return JS_NewStringLen(ctx, text.data(), text.size());
}

JSValue JsRuntime::Impl::js_selection_copy(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  auto* self = from_ctx(ctx);
  std::string text = self->services.get_selected_text ? self->services.get_selected_text() : "";
  if (text.empty()) {
    JSValue resolving[2];
    JSValue p = JS_NewPromiseCapability(ctx, resolving);
    if (!JS_IsException(p)) {
      JSValue empty = JS_NewStringLen(ctx, "", 0);
      JSValue r = JS_Call(ctx, resolving[0], JS_UNDEFINED, 1, &empty);
      JS_FreeValue(ctx, r);
      JS_FreeValue(ctx, empty);
      JS_FreeValue(ctx, resolving[0]);
      JS_FreeValue(ctx, resolving[1]);
    }
    return p;
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;
  self->pending_copy_texts[pid] = text;

  if (self->services.clipboard_write) {
    self->services.clipboard_write(pid, std::move(text));
  } else {
    self->settle_promise_internal(pid, NativeAsyncResult::resolve(NativeValue(nullptr)));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_selection_clear(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  auto* self = from_ctx(ctx);
  if (self->services.clear_selection) {
    self->services.clear_selection();
  }
  return JS_UNDEFINED;
}

// ---- Storage API (P3) ----
JSValue JsRuntime::Impl::js_storage_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1) return JS_NULL;
  std::string key = js_to_std_string(ctx, argv[0]);
  if (self->services.storage.get) {
    if (auto v = self->services.storage.get(key)) {
      return JS_NewStringLen(ctx, v->data(), v->size());
    }
    return JS_NULL;
  }
  if (auto it = self->fallback_storage.find(key); it != self->fallback_storage.end()) {
    return JS_NewStringLen(ctx, it->second.data(), it->second.size());
  }
  return JS_NULL;
}

JSValue JsRuntime::Impl::js_storage_set(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 2) return JS_UNDEFINED;
  std::string key = js_to_std_string(ctx, argv[0]);
  std::string val = js_to_std_string(ctx, argv[1]);
  if (self->services.storage.set) {
    self->services.storage.set(key, val);
  } else {
    self->fallback_storage[std::move(key)] = std::move(val);
  }
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_storage_remove(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1) return JS_UNDEFINED;
  std::string key = js_to_std_string(ctx, argv[0]);
  if (self->services.storage.remove) {
    self->services.storage.remove(key);
  } else {
    self->fallback_storage.erase(key);
  }
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_storage_clear(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  auto* self = from_ctx(ctx);
  if (self->services.storage.clear) {
    self->services.storage.clear();
  } else {
    self->fallback_storage.clear();
  }
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_storage_keys(JSContext* ctx, JSValueConst, int, JSValueConst*) {
  auto* self = from_ctx(ctx);
  JSValue arr = JS_NewArray(ctx);
  if (self->services.storage.keys) {
    auto ks = self->services.storage.keys();
    for (uint32_t i = 0; i < ks.size(); ++i) {
      JS_SetPropertyUint32(ctx, arr, i, JS_NewStringLen(ctx, ks[i].data(), ks[i].size()));
    }
  } else {
    uint32_t idx = 0;
    for (const auto& [k, _] : self->fallback_storage) {
      JS_SetPropertyUint32(ctx, arr, idx++, JS_NewStringLen(ctx, k.data(), k.size()));
    }
  }
  return arr;
}

void JsRuntime::Impl::settle_promise_internal(uint64_t promise_id, const NativeAsyncResult& result) {
  auto it = pending_promises.find(promise_id);
  if (it == pending_promises.end()) return;
  uint32_t res_h = it->second.resolve_handle;
  uint32_t rej_h = it->second.reject_handle;
  pending_promises.erase(it);

  std::optional<std::string> copy_text;
  if (auto cit = pending_copy_texts.find(promise_id); cit != pending_copy_texts.end()) {
    copy_text = std::move(cit->second);
    pending_copy_texts.erase(cit);
  }

  if (result.ok) {
    JSValue v = copy_text.has_value()
                    ? JS_NewStringLen(ctx, copy_text->data(), copy_text->size())
                    : detail::native_value_to_js(ctx, result.value);
    JSValue r = JS_Call(ctx, get_retained(res_h), JS_UNDEFINED, 1, &v);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, v);
  } else {
    JSValue err = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, result.error.c_str()));
    JSValue r = JS_Call(ctx, get_retained(rej_h), JS_UNDEFINED, 1, &err);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, err);
  }
  release(res_h);
  release(rej_h);
}

// ---- Dynamic C++ NativeRegistry module bridge ----
JSValue JsRuntime::Impl::js_native_sync_call(JSContext* ctx,
                                   JSValueConst,
                                   int argc,
                                   JSValueConst* argv,
                                   int,
                                   JSValue* data) {
  uint32_t lo = 0, hi = 0;
  JS_ToUint32(ctx, &lo, data[0]);
  JS_ToUint32(ctx, &hi, data[1]);
  auto* fn = reinterpret_cast<const NativeSyncFn*>(
      (static_cast<uintptr_t>(hi) << 32) | static_cast<uintptr_t>(lo));
  if (!fn || !(*fn)) return JS_UNDEFINED;

  std::vector<NativeValue> args;
  args.reserve(static_cast<size_t>(argc));
  for (int i = 0; i < argc; ++i) {
    args.push_back(detail::js_to_native_value(ctx, argv[i]));
  }
  try {
    NativeValue res = (*fn)(args);
    return detail::native_value_to_js(ctx, res);
  } catch (const std::exception& e) {
    return JS_ThrowInternalError(ctx, "%s", e.what());
  }
}

JSValue JsRuntime::Impl::js_native_async_call(JSContext* ctx,
                                    JSValueConst,
                                    int argc,
                                    JSValueConst* argv,
                                    int,
                                    JSValue* data) {
  auto* self = from_ctx(ctx);
  uint32_t lo = 0, hi = 0;
  JS_ToUint32(ctx, &lo, data[0]);
  JS_ToUint32(ctx, &hi, data[1]);
  auto* fn = reinterpret_cast<const NativeAsyncFn*>(
      (static_cast<uintptr_t>(hi) << 32) | static_cast<uintptr_t>(lo));
  if (!fn || !(*fn)) return JS_UNDEFINED;

  std::vector<NativeValue> args;
  args.reserve(static_cast<size_t>(argc));
  for (int i = 0; i < argc; ++i) {
    args.push_back(detail::js_to_native_value(ctx, argv[i]));
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  auto post = self->services.post_async_result;
  (*fn)(args, [self, pid, post](NativeAsyncResult res) {
    if (post) {
      post(pid, std::move(res));
    } else {
      self->settle_promise_internal(pid, res);
    }
  });
  return promise;
}

int JsRuntime::Impl::init_mod_registry(JSContext* ctx, JSModuleDef* m) {
  auto* self = from_ctx(ctx);
  auto it = self->module_specs.find(m);
  if (it == self->module_specs.end() || !it->second) return -1;
  const NativeModuleSpec& spec = *it->second;

  for (const auto& [name, fn] : spec.sync_fns) {
    uintptr_t ptr = reinterpret_cast<uintptr_t>(&fn);
    JSValue d[2] = {
        JS_NewUint32(ctx, static_cast<uint32_t>(ptr & 0xFFFFFFFFu)),
        JS_NewUint32(ctx, static_cast<uint32_t>((ptr >> 32) & 0xFFFFFFFFu)),
    };
    JSValue f = JS_NewCFunctionData(ctx, &Impl::js_native_sync_call, 0, 0, 2, d);
    JS_FreeValue(ctx, d[0]);
    JS_FreeValue(ctx, d[1]);
    JS_SetModuleExport(ctx, m, name.c_str(), f);
  }

  for (const auto& [name, fn] : spec.async_fns) {
    uintptr_t ptr = reinterpret_cast<uintptr_t>(&fn);
    JSValue d[2] = {
        JS_NewUint32(ctx, static_cast<uint32_t>(ptr & 0xFFFFFFFFu)),
        JS_NewUint32(ctx, static_cast<uint32_t>((ptr >> 32) & 0xFFFFFFFFu)),
    };
    JSValue f = JS_NewCFunctionData(ctx, &Impl::js_native_async_call, 0, 0, 2, d);
    JS_FreeValue(ctx, d[0]);
    JS_FreeValue(ctx, d[1]);
    JS_SetModuleExport(ctx, m, name.c_str(), f);
  }
  return 0;
}

}  // namespace cppsh
