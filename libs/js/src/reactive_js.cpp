#include "runtime_impl.hpp"

namespace cppsh {

JSValue JsRuntime::Impl::make_signal_js(SignalId id, JSValueConst initial) {
  set_signal_val(id, initial);

  JSValue id_data[2] = {JS_NewUint32(ctx, id.index), JS_NewUint32(ctx, id.generation)};
  JSValue getter = JS_NewCFunctionData(ctx, &Impl::js_signal_get, 0, 0, 2, id_data);
  JSValue setter = JS_NewCFunctionData(ctx, &Impl::js_signal_set, 1, 0, 2, id_data);
  JSValue updater = JS_NewCFunctionData(ctx, &Impl::js_signal_update, 1, 0, 2, id_data);
  JS_FreeValue(ctx, id_data[0]);
  JS_FreeValue(ctx, id_data[1]);

  JS_DefinePropertyValueStr(ctx, getter, "set", setter, JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, getter, "update", updater, JS_PROP_C_W_E);
  return getter;
}

JSValue JsRuntime::Impl::make_readonly_signal_js(SignalId id) {
  JSValue id_data[2] = {JS_NewUint32(ctx, id.index), JS_NewUint32(ctx, id.generation)};
  JSValue getter = JS_NewCFunctionData(ctx, &Impl::js_signal_get, 0, 0, 2, id_data);
  JS_FreeValue(ctx, id_data[0]);
  JS_FreeValue(ctx, id_data[1]);
  return getter;
}

void JsRuntime::Impl::sync_env_signals(const EnvState& env) {
  bool size_chg = (env.window_size != current_env.window_size);
  bool scheme_chg = (env.color_scheme != current_env.color_scheme);
  bool scale_chg = (std::fabs(env.scale_factor - current_env.scale_factor) > 0.001f);
  current_env = env;

  graph.batch([&]() {
    if (size_chg || JS_IsUndefined(get_signal_val(env_window_size_sig))) {
      JSValue sz = JS_NewObject(ctx);
      JS_DefinePropertyValueStr(ctx, sz, "width", JS_NewFloat64(ctx, env.window_size.width), JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(ctx, sz, "height", JS_NewFloat64(ctx, env.window_size.height), JS_PROP_C_W_E);
      set_signal_val(env_window_size_sig, sz);
      JS_FreeValue(ctx, sz);
      if (size_chg) graph.notify_signal(env_window_size_sig);
    }
    if (scheme_chg || JS_IsUndefined(get_signal_val(env_color_scheme_sig))) {
      JSValue cs = JS_NewString(ctx, env.color_scheme == ColorScheme::Dark ? "dark" : "light");
      set_signal_val(env_color_scheme_sig, cs);
      JS_FreeValue(ctx, cs);
      if (scheme_chg) graph.notify_signal(env_color_scheme_sig);
    }
    if (scale_chg || JS_IsUndefined(get_signal_val(env_scale_factor_sig))) {
      JSValue sf = JS_NewFloat64(ctx, env.scale_factor);
      set_signal_val(env_scale_factor_sig, sf);
      JS_FreeValue(ctx, sf);
      if (scale_chg) graph.notify_signal(env_scale_factor_sig);
    }
  });
}

// ---- Reactive JS bindings ----
JSValue JsRuntime::Impl::js_signal_get(JSContext* ctx,
                             JSValueConst /*this_val*/,
                             int /*argc*/,
                             JSValueConst* /*argv*/,
                             int /*magic*/,
                             JSValue* data) {
  auto* self = from_ctx(ctx);
  uint32_t idx = 0, gen = 0;
  JS_ToUint32(ctx, &idx, data[0]);
  JS_ToUint32(ctx, &gen, data[1]);
  SignalId id{idx, gen};
  self->graph.track_signal(id);
  return JS_DupValue(ctx, self->get_signal_val(id));
}

JSValue JsRuntime::Impl::js_signal_set(JSContext* ctx,
                             JSValueConst /*this_val*/,
                             int argc,
                             JSValueConst* argv,
                             int /*magic*/,
                             JSValue* data) {
  auto* self = from_ctx(ctx);
  uint32_t idx = 0, gen = 0;
  JS_ToUint32(ctx, &idx, data[0]);
  JS_ToUint32(ctx, &gen, data[1]);
  SignalId id{idx, gen};
  JSValueConst next = (argc > 0) ? argv[0] : JS_UNDEFINED;
  if (!js_strict_equal(ctx, self->get_signal_val(id), next)) {
    self->set_signal_val(id, next);
    self->graph.notify_signal(id);
  }
  return JS_DupValue(ctx, next);
}

JSValue JsRuntime::Impl::js_signal_update(JSContext* ctx,
                                JSValueConst /*this_val*/,
                                int argc,
                                JSValueConst* argv,
                                int /*magic*/,
                                JSValue* data) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "signal.update expects a function");
  }
  uint32_t idx = 0, gen = 0;
  JS_ToUint32(ctx, &idx, data[0]);
  JS_ToUint32(ctx, &gen, data[1]);
  SignalId id{idx, gen};

  JSValue cur = JS_DupValue(ctx, self->get_signal_val(id));
  JSValue next = JS_UNDEFINED;
  self->graph.untracked([&]() { next = JS_Call(ctx, argv[0], JS_UNDEFINED, 1, &cur); });
  JS_FreeValue(ctx, cur);
  if (JS_IsException(next)) return next;

  if (!js_strict_equal(ctx, self->get_signal_val(id), next)) {
    self->set_signal_val(id, next);
    self->graph.notify_signal(id);
  }
  return next;
}

JSValue JsRuntime::Impl::js_signal(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  SignalId id = self->graph.create_signal();
  JSValueConst init = (argc > 0) ? argv[0] : JS_UNDEFINED;
  return self->make_signal_js(id, init);
}

JSValue JsRuntime::Impl::js_computed(JSContext* ctx,
                           JSValueConst /*this_val*/,
                           int argc,
                           JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "computed expects a function");
  }
  uint32_t fn_handle = self->retain(argv[0]);
  auto val_handle = std::make_shared<uint32_t>(self->retain(JS_UNDEFINED));
  auto initialized = std::make_shared<bool>(false);

  self->graph.on_cleanup([self, fn_handle, val_handle]() mutable {
    self->release(fn_handle);
    self->release(*val_handle);
  });

  ComputationId id = self->graph.create_memo([self, fn_handle, val_handle, initialized]() -> bool {
    JSValueConst fn = self->get_retained(fn_handle);
    JSValue next = JS_Call(self->ctx, fn, JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(next)) {
      self->report_error(format_js_exception(self->ctx));
      JS_FreeValue(self->ctx, next);
      return false;
    }
    bool changed =
        !(*initialized) || !js_strict_equal(self->ctx, self->get_retained(*val_handle), next);
    *initialized = true;
    self->set_retained(*val_handle, next);
    JS_FreeValue(self->ctx, next);
    return changed;
  });

  JSValue data[3] = {
      JS_NewUint32(ctx, id.index),
      JS_NewUint32(ctx, id.generation),
      JS_NewUint32(ctx, *val_handle),
  };
  JSValue getter = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        auto* rt_impl = from_ctx(c);
        uint32_t idx = 0, gen = 0, vh = 0;
        JS_ToUint32(c, &idx, d[0]);
        JS_ToUint32(c, &gen, d[1]);
        JS_ToUint32(c, &vh, d[2]);
        rt_impl->graph.track_memo(ComputationId{idx, gen});
        return JS_DupValue(c, rt_impl->get_retained(vh));
      },
      0,
      0,
      3,
      data);
  JS_FreeValue(ctx, data[0]);
  JS_FreeValue(ctx, data[1]);
  JS_FreeValue(ctx, data[2]);
  return getter;
}

JSValue JsRuntime::Impl::js_effect(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "effect expects a function");
  }
  uint32_t fn_handle = self->retain(argv[0]);
  self->graph.on_cleanup([self, fn_handle]() mutable { self->release(fn_handle); });
  self->graph.create_effect([self, fn_handle]() {
    JSValueConst fn = self->get_retained(fn_handle);
    JSValue res = JS_Call(self->ctx, fn, JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(res)) {
      self->report_error(format_js_exception(self->ctx));
    }
    JS_FreeValue(self->ctx, res);
  });
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_batch(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "batch expects a function");
  }
  JSValue res = JS_UNDEFINED;
  self->graph.batch([&]() { res = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, nullptr); });
  return res;
}

JSValue JsRuntime::Impl::js_untracked(JSContext* ctx,
                            JSValueConst /*this_val*/,
                            int argc,
                            JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "untracked expects a function");
  }
  JSValue res = JS_UNDEFINED;
  self->graph.untracked([&]() { res = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, nullptr); });
  return res;
}

JSValue JsRuntime::Impl::js_cleanup(JSContext* ctx,
                          JSValueConst /*this_val*/,
                          int argc,
                          JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "cleanup expects a function");
  }
  uint32_t fn_handle = self->retain(argv[0]);
  self->graph.on_cleanup([self, fn_handle]() mutable {
    JSValueConst fn = self->get_retained(fn_handle);
    if (JS_IsFunction(self->ctx, fn)) {
      JSValue res = JS_Call(self->ctx, fn, JS_UNDEFINED, 0, nullptr);
      if (JS_IsException(res)) {
        self->report_error(format_js_exception(self->ctx));
      }
      JS_FreeValue(self->ctx, res);
    }
    self->release(fn_handle);
  });
  return JS_UNDEFINED;
}

// ---- P3: Context API (`context(defaultValue)` -> callable reader with `.Provider`) ----
JSValue JsRuntime::Impl::js_context_read(JSContext* ctx,
                               JSValueConst,
                               int,
                               JSValueConst*,
                               int,
                               JSValue* data) {
  auto* self = from_ctx(ctx);
  uint32_t ctx_id = 0;
  JS_ToUint32(ctx, &ctx_id, data[0]);
  if (auto h = self->graph.get_context(ctx_id)) {
    return JS_DupValue(ctx, self->get_retained(*h));
  }
  if (auto it = self->context_defaults.find(ctx_id); it != self->context_defaults.end()) {
    return JS_DupValue(ctx, self->get_retained(it->second));
  }
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_context_provider(JSContext* ctx,
                                   JSValueConst,
                                   int argc,
                                   JSValueConst* argv,
                                   int,
                                   JSValue* data) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;
  uint32_t ctx_id = 0;
  JS_ToUint32(ctx, &ctx_id, data[0]);

  JSValue val = JS_GetProperty(ctx, argv[0], self->atoms.value);
  uint32_t val_handle = self->retain(val);
  JS_FreeValue(ctx, val);

  OwnerId child_owner = self->graph.create_child_owner(self->graph.current_owner());
  JSValue rendered = JS_NULL;
  self->graph.run_with_owner(child_owner, [&]() {
    self->graph.on_cleanup([self, val_handle]() mutable { self->release(val_handle); });
    self->graph.set_context(ctx_id, val_handle);

    JSPropertyDescriptor desc{};
    if (JS_GetOwnProperty(ctx, &desc, argv[0], self->atoms.children) > 0) {
      if ((desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, desc.getter)) {
        rendered = JS_Call(ctx, desc.getter, JS_UNDEFINED, 0, nullptr);
      } else if (JS_IsFunction(ctx, desc.value)) {
        rendered = JS_Call(ctx, desc.value, JS_UNDEFINED, 0, nullptr);
      } else {
        rendered = JS_DupValue(ctx, desc.value);
      }
      JS_FreeValue(ctx, desc.value);
      JS_FreeValue(ctx, desc.getter);
      JS_FreeValue(ctx, desc.setter);
    }
  });
  return rendered;
}

JSValue JsRuntime::Impl::js_create_context(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  uint32_t ctx_id = self->next_context_id++;
  JSValueConst def = (argc > 0) ? argv[0] : JS_UNDEFINED;
  self->context_defaults[ctx_id] = self->retain(def);

  JSValue id_val = JS_NewUint32(ctx, ctx_id);
  JSValue reader = JS_NewCFunctionData(ctx, &Impl::js_context_read, 0, 0, 1, &id_val);
  JSValue provider = JS_NewCFunctionData(ctx, &Impl::js_context_provider, 1, 0, 1, &id_val);
  JS_FreeValue(ctx, id_val);

  JS_DefinePropertyValueStr(ctx, reader, "Provider", provider, JS_PROP_C_W_E);
  return reader;
}

// ---- P3: ErrorBoundary component ----
JSValue JsRuntime::Impl::js_error_boundary(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;

  uint32_t sid = self->next_state_id++;
  auto state = std::make_unique<ErrorBoundaryState>();
  ErrorBoundaryState* st = state.get();
  st->parent_owner = self->graph.current_owner();
  st->error_sig = self->graph.create_signal();
  self->set_signal_val(st->error_sig, JS_NULL);

  JSValue fb = JS_GetProperty(ctx, argv[0], self->atoms.fallback);
  if (!JS_IsUndefined(fb) && !JS_IsNull(fb)) {
    st->fallback_handle = self->retain(fb);
  }
  JS_FreeValue(ctx, fb);

  JSPropertyDescriptor cdesc{};
  if (JS_GetOwnProperty(ctx, &cdesc, argv[0], self->atoms.children) > 0) {
    if ((cdesc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, cdesc.getter)) {
      st->children_handle = self->retain(cdesc.getter);
    } else {
      st->children_handle = self->retain(cdesc.value);
    }
    JS_FreeValue(ctx, cdesc.value);
    JS_FreeValue(ctx, cdesc.getter);
    JS_FreeValue(ctx, cdesc.setter);
  }

  self->error_boundaries[sid] = std::move(state);

  self->graph.on_cleanup([self, sid]() {
    auto it = self->error_boundaries.find(sid);
    if (it == self->error_boundaries.end()) return;
    auto st_ptr = std::move(it->second);
    self->error_boundaries.erase(it);
    st_ptr->disposed = true;
    if (st_ptr->branch_owner.valid()) {
      self->graph.dispose_owner(st_ptr->branch_owner);
      st_ptr->branch_owner = OwnerId{};
    }
    if (st_ptr->result_handle != 0) {
      self->destroy_js_value_nodes(self->get_retained(st_ptr->result_handle));
      self->release(st_ptr->result_handle);
    }
    self->free_signal(st_ptr->error_sig);
    self->release(st_ptr->fallback_handle);
    self->release(st_ptr->children_handle);
  });

  JSValue d_val = JS_NewUint32(ctx, sid);
  JSValue accessor = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        auto* rt_impl = from_ctx(c);
        uint32_t id = 0;
        JS_ToUint32(c, &id, d[0]);
        auto it = rt_impl->error_boundaries.find(id);
        if (it == rt_impl->error_boundaries.end() || it->second->disposed) return JS_NULL;
        ErrorBoundaryState* eb = it->second.get();

        rt_impl->graph.track_signal(eb->error_sig);
        JSValueConst err_val = rt_impl->get_signal_val(eb->error_sig);

        // Dispose previous branch
        if (eb->branch_owner.valid()) {
          rt_impl->graph.dispose_owner(eb->branch_owner);
          eb->branch_owner = OwnerId{};
        }
        if (eb->result_handle != 0) {
          rt_impl->destroy_js_value_nodes(rt_impl->get_retained(eb->result_handle));
          rt_impl->release(eb->result_handle);
        }

        if (!JS_IsNull(err_val) && !JS_IsUndefined(err_val)) {
          // Render fallback(error, reset)
          if (eb->fallback_handle != 0) {
            eb->branch_owner = rt_impl->graph.create_child_owner(std::nullopt, eb->parent_owner);
            rt_impl->graph.run_with_owner(eb->branch_owner, [&]() {
              JSValueConst fb_fn = rt_impl->get_retained(eb->fallback_handle);
              JSValue res = JS_UNDEFINED;
              if (JS_IsFunction(c, fb_fn)) {
                JSValue reset_data = JS_NewUint32(c, id);
                JSValue reset_fn = JS_NewCFunctionData(
                    c,
                    [](JSContext* rc, JSValueConst, int, JSValueConst*, int, JSValue* rd) -> JSValue {
                      auto* ri = from_ctx(rc);
                      uint32_t bid = 0;
                      JS_ToUint32(rc, &bid, rd[0]);
                      if (auto bit = ri->error_boundaries.find(bid);
                          bit != ri->error_boundaries.end() && !bit->second->disposed) {
                        ri->set_signal_val(bit->second->error_sig, JS_NULL);
                        ri->graph.notify_signal(bit->second->error_sig);
                      }
                      return JS_UNDEFINED;
                    },
                    0,
                    0,
                    1,
                    &reset_data);
                JS_FreeValue(c, reset_data);
                JSValue args[2] = {JS_DupValue(c, err_val), reset_fn};
                res = JS_Call(c, fb_fn, JS_UNDEFINED, 2, args);
                JS_FreeValue(c, args[0]);
                JS_FreeValue(c, args[1]);
              } else {
                res = JS_DupValue(c, fb_fn);
              }
              if (!JS_IsException(res)) {
                eb->result_handle = rt_impl->retain(res);
              } else {
                rt_impl->report_error(format_js_exception(c));
              }
              JS_FreeValue(c, res);
            });
          }
        } else if (eb->children_handle != 0) {
          eb->branch_owner = rt_impl->graph.create_child_owner(std::nullopt, eb->parent_owner);
          bool caught_sync = false;
          std::string sync_err;
          rt_impl->graph.run_with_owner(eb->branch_owner, [&]() {
            rt_impl->graph.set_error_handler([rt_impl, id](const std::string& msg) {
              if (auto bit = rt_impl->error_boundaries.find(id);
                  bit != rt_impl->error_boundaries.end() && !bit->second->disposed) {
                JSValue s = JS_NewStringLen(rt_impl->ctx, msg.data(), msg.size());
                rt_impl->set_signal_val(bit->second->error_sig, s);
                JS_FreeValue(rt_impl->ctx, s);
                rt_impl->graph.notify_signal(bit->second->error_sig);
              }
            });
            JSValueConst ch = rt_impl->get_retained(eb->children_handle);
            JSValue res = JS_IsFunction(c, ch) ? JS_Call(c, ch, JS_UNDEFINED, 0, nullptr)
                                               : JS_DupValue(c, ch);
            if (JS_IsException(res)) {
              caught_sync = true;
              sync_err = format_js_exception(c);
            } else {
              eb->result_handle = rt_impl->retain(res);
            }
            JS_FreeValue(c, res);
          });
          if (caught_sync) {
            JSValue s = JS_NewStringLen(c, sync_err.data(), sync_err.size());
            rt_impl->set_signal_val(eb->error_sig, s);
            JS_FreeValue(c, s);
            // Immediately re-evaluate to render fallback synchronously!
            rt_impl->graph.notify_signal(eb->error_sig);
            return JS_NULL;
          }
        }

        return eb->result_handle != 0 ? JS_DupValue(c, rt_impl->get_retained(eb->result_handle))
                                      : JS_NULL;
      },
      0,
      0,
      1,
      &d_val);
  JS_FreeValue(ctx, d_val);
  return accessor;
}

JSValue JsRuntime::Impl::js_mount(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "mount expects a function");
  }
  if (self->mount_owner.has_value()) {
    self->graph.dispose_owner(*self->mount_owner);
    self->mount_owner.reset();
  }
  JSValue err_ret = JS_UNDEFINED;
  self->mount_owner = self->graph.create_root([&](OwnerId /*root*/) {
    JSValue root_child = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(root_child)) {
      err_ret = root_child;
      return;
    }
    self->append_static_child(kRootNodeId, root_child);
    JS_FreeValue(ctx, root_child);
  });
  return err_ret;
}

}  // namespace cppsh
