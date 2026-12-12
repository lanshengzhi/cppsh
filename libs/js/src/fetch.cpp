#include "runtime_impl.hpp"

#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cppsh {

namespace {

constexpr uint8_t kEmptyByte = 0;

JSValue make_type_error(JSContext* ctx, const char* msg) {
  JS_ThrowTypeError(ctx, "%s", msg);
  return JS_GetException(ctx);
}

JSValue make_error(JSContext* ctx, std::string_view msg) {
  JSValue err = JS_NewError(ctx);
  JS_SetPropertyStr(ctx, err, "message", JS_NewStringLen(ctx, msg.data(), msg.size()));
  return err;
}

JSValue make_resolved_promise(JSContext* ctx, JSValueConst val) {
  JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
  JSValue p = JS_NewPromiseCapability(ctx, resolving);
  if (JS_IsException(p)) return p;
  JSValue arg = JS_DupValue(ctx, val);
  JSValue r = JS_Call(ctx, resolving[0], JS_UNDEFINED, 1, &arg);
  JS_FreeValue(ctx, arg);
  JS_FreeValue(ctx, r);
  JS_FreeValue(ctx, resolving[0]);
  JS_FreeValue(ctx, resolving[1]);
  return p;
}

JSValue make_rejected_promise(JSContext* ctx, JSValueConst reason) {
  JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
  JSValue p = JS_NewPromiseCapability(ctx, resolving);
  if (JS_IsException(p)) return p;
  JSValue arg = JS_DupValue(ctx, reason);
  JSValue r = JS_Call(ctx, resolving[1], JS_UNDEFINED, 1, &arg);
  JS_FreeValue(ctx, arg);
  JS_FreeValue(ctx, r);
  JS_FreeValue(ctx, resolving[0]);
  JS_FreeValue(ctx, resolving[1]);
  return p;
}

JSValue make_read_result(JSContext* ctx, bool done, JSValue val_owned) {
  JSValue obj = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(ctx, obj, "done", JS_NewBool(ctx, done ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, obj, "value", val_owned, JS_PROP_C_W_E);
  return obj;
}

JSValue make_uint8_array_from_bytes(JSContext* ctx, const uint8_t* data, size_t len) {
  return JS_NewUint8ArrayCopy(ctx, (len > 0 && data) ? data : &kEmptyByte, len);
}

JSValue make_array_buffer_from_bytes(JSContext* ctx, const uint8_t* data, size_t len) {
  return JS_NewArrayBufferCopy(ctx, (len > 0 && data) ? data : &kEmptyByte, len);
}

}  // namespace

struct JsRuntime::Impl::FetchState {
  struct StreamState {
    enum class Phase : uint8_t {
      PendingHeaders,
      Streaming,
      Closed,
      Errored,
    };

    enum class ConsumerKind : uint8_t {
      None,
      Reader,
      Text,
      Json,
      ArrayBuffer,
      Bytes,
    };

    struct PendingRead {
      uint32_t resolve_h = 0;
      uint32_t reject_h = 0;
      std::shared_ptr<bool> auto_release_flag;  // Non-null for `for await` async iterator reads
    };

    uint64_t fetch_id = 0;
    std::shared_ptr<JsRuntime::Impl*> impl_ref;

    Phase phase = Phase::PendingHeaders;
    bool body_used = false;
    bool reader_locked = false;

    HttpResponseHead head;

    uint32_t fetch_resolve_h = 0;
    uint32_t fetch_reject_h = 0;

    uint32_t signal_h = 0;
    uint64_t abort_cb_id = 0;

    std::deque<std::vector<uint8_t>> chunks;
    std::deque<PendingRead> pending_reads;

    uint32_t reader_closed_resolve_h = 0;
    uint32_t reader_closed_reject_h = 0;

    ConsumerKind consumer = ConsumerKind::None;
    uint32_t consumer_resolve_h = 0;
    uint32_t consumer_reject_h = 0;

    uint32_t error_h = 0;

    void detach_signal(JsRuntime::Impl* self) {
      if (signal_h != 0) {
        if (abort_cb_id != 0) {
          self->detach_abort_callback(self->get_retained(signal_h), abort_cb_id);
          abort_cb_id = 0;
        }
        self->release(signal_h);
      }
    }

    void release_all_handles(JsRuntime::Impl* self) {
      detach_signal(self);
      self->release(fetch_resolve_h);
      self->release(fetch_reject_h);
      for (auto& pr : pending_reads) {
        self->release(pr.resolve_h);
        self->release(pr.reject_h);
      }
      pending_reads.clear();
      self->release(reader_closed_resolve_h);
      self->release(reader_closed_reject_h);
      self->release(consumer_resolve_h);
      self->release(consumer_reject_h);
      self->release(error_h);
    }

    ~StreamState() {
      if (impl_ref && *impl_ref) {
        release_all_handles(*impl_ref);
      }
    }
  };

  struct ResponseObj {
    std::shared_ptr<StreamState> stream;
    JSValue cached_headers = JS_UNDEFINED;
    JSValue cached_body = JS_UNDEFINED;
  };

  struct BodyObj {
    std::shared_ptr<StreamState> stream;
  };

  struct ReaderObj {
    std::shared_ptr<StreamState> stream;
    std::shared_ptr<bool> released = std::make_shared<bool>(false);
    JSValue cached_closed = JS_UNDEFINED;
  };

  JSClassID response_class_id = 0;
  JSClassID body_class_id = 0;
  JSClassID reader_class_id = 0;
  JSAtom async_iter_atom = JS_ATOM_NULL;

  std::shared_ptr<JsRuntime::Impl*> impl_ref;
  std::unordered_map<uint64_t, std::shared_ptr<StreamState>> active_fetches;

  static void response_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
    auto* obj = static_cast<ResponseObj*>(JS_GetOpaque(val, JS_GetClassID(val)));
    if (!obj) return;
    if (!JS_IsUndefined(obj->cached_headers)) JS_MarkValue(rt, obj->cached_headers, mark_func);
    if (!JS_IsUndefined(obj->cached_body)) JS_MarkValue(rt, obj->cached_body, mark_func);
  }

  static void response_finalizer(JSRuntime* rt, JSValue val) {
    auto* obj = static_cast<ResponseObj*>(JS_GetOpaque(val, JS_GetClassID(val)));
    if (!obj) return;
    JS_FreeValueRT(rt, obj->cached_headers);
    JS_FreeValueRT(rt, obj->cached_body);
    delete obj;
  }

  static void body_finalizer(JSRuntime* /*rt*/, JSValue val) {
    auto* obj = static_cast<BodyObj*>(JS_GetOpaque(val, JS_GetClassID(val)));
    delete obj;
  }

  static void reader_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
    auto* obj = static_cast<ReaderObj*>(JS_GetOpaque(val, JS_GetClassID(val)));
    if (!obj) return;
    if (!JS_IsUndefined(obj->cached_closed)) JS_MarkValue(rt, obj->cached_closed, mark_func);
  }

  static void reader_finalizer(JSRuntime* rt, JSValue val) {
    auto* obj = static_cast<ReaderObj*>(JS_GetOpaque(val, JS_GetClassID(val)));
    if (!obj) return;
    JS_FreeValueRT(rt, obj->cached_closed);
    delete obj;
  }

  static std::vector<uint8_t> drain_chunks_to_buffer(StreamState& st) {
    size_t total = 0;
    for (const auto& c : st.chunks) total += c.size();
    std::vector<uint8_t> out;
    out.reserve(total);
    for (const auto& c : st.chunks) {
      out.insert(out.end(), c.begin(), c.end());
    }
    st.chunks.clear();
    return out;
  }

  static void settle_whole_body_promise(JSContext* ctx,
                                        StreamState::ConsumerKind kind,
                                        const std::vector<uint8_t>& buf,
                                        JSValueConst resolve_fn,
                                        JSValueConst reject_fn) {
    switch (kind) {
      case StreamState::ConsumerKind::Text: {
        const char* ptr = buf.empty() ? "" : reinterpret_cast<const char*>(buf.data());
        JSValue str = JS_NewStringLen(ctx, ptr, buf.size());
        JSValue r = JS_Call(ctx, resolve_fn, JS_UNDEFINED, 1, &str);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, str);
        break;
      }
      case StreamState::ConsumerKind::Json: {
        // JS_ParseJSON requires a NUL-terminated buffer at buf[buf_len].
        std::string json_str(
            buf.empty() ? "" : reinterpret_cast<const char*>(buf.data()), buf.size());
        JSValue parsed = JS_ParseJSON(ctx, json_str.c_str(), json_str.size(), "<fetch>");
        if (JS_IsException(parsed)) {
          JSValue exc = JS_GetException(ctx);
          JSValue r = JS_Call(ctx, reject_fn, JS_UNDEFINED, 1, &exc);
          JS_FreeValue(ctx, r);
          JS_FreeValue(ctx, exc);
        } else {
          JSValue r = JS_Call(ctx, resolve_fn, JS_UNDEFINED, 1, &parsed);
          JS_FreeValue(ctx, r);
          JS_FreeValue(ctx, parsed);
        }
        break;
      }
      case StreamState::ConsumerKind::ArrayBuffer: {
        JSValue ab = make_array_buffer_from_bytes(ctx, buf.data(), buf.size());
        JSValue r = JS_Call(ctx, resolve_fn, JS_UNDEFINED, 1, &ab);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, ab);
        break;
      }
      case StreamState::ConsumerKind::Bytes: {
        JSValue u8 = make_uint8_array_from_bytes(ctx, buf.data(), buf.size());
        JSValue r = JS_Call(ctx, resolve_fn, JS_UNDEFINED, 1, &u8);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, u8);
        break;
      }
      case StreamState::ConsumerKind::None:
      case StreamState::ConsumerKind::Reader:
        break;
    }
  }

  static FetchState* from(JSContext* ctx) noexcept {
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    return self ? self->fetch_state.get() : nullptr;
  }

  static ResponseObj* get_response(JSContext* ctx, JSValueConst this_val) {
    auto* fs = from(ctx);
    return fs ? static_cast<ResponseObj*>(JS_GetOpaque2(ctx, this_val, fs->response_class_id))
              : nullptr;
  }

  static BodyObj* get_body(JSContext* ctx, JSValueConst this_val) {
    auto* fs = from(ctx);
    return fs ? static_cast<BodyObj*>(JS_GetOpaque2(ctx, this_val, fs->body_class_id)) : nullptr;
  }

  static ReaderObj* get_reader(JSContext* ctx, JSValueConst this_val) {
    auto* fs = from(ctx);
    return fs ? static_cast<ReaderObj*>(JS_GetOpaque2(ctx, this_val, fs->reader_class_id))
              : nullptr;
  }

  JSValue create_response_js(JSContext* ctx, std::shared_ptr<StreamState> st) {
    JSValue proto = JS_GetClassProto(ctx, response_class_id);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, response_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;
    auto* wrapper = new ResponseObj();
    wrapper->stream = std::move(st);
    JS_SetOpaque(obj, wrapper);
    return obj;
  }

  JSValue create_body_js(JSContext* ctx, std::shared_ptr<StreamState> st) {
    JSValue proto = JS_GetClassProto(ctx, body_class_id);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, body_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;
    auto* wrapper = new BodyObj();
    wrapper->stream = std::move(st);
    JS_SetOpaque(obj, wrapper);
    return obj;
  }

  JSValue create_reader_js(JSContext* ctx, std::shared_ptr<StreamState> st) {
    JSValue proto = JS_GetClassProto(ctx, reader_class_id);
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, reader_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) return obj;
    auto* wrapper = new ReaderObj();
    wrapper->stream = std::move(st);
    JS_SetOpaque(obj, wrapper);
    return obj;
  }

  static void fail_stream(JsRuntime::Impl* self,
                          const std::shared_ptr<StreamState>& st,
                          JSValueConst reason) {
    if (st->phase == StreamState::Phase::Closed || st->phase == StreamState::Phase::Errored) {
      return;
    }
    JSContext* ctx = self->ctx;
    st->phase = StreamState::Phase::Errored;
    self->set_retained(st->error_h, reason);
    st->chunks.clear();
    st->detach_signal(self);
    if (self->fetch_state) {
      self->fetch_state->active_fetches.erase(st->fetch_id);
    }

    if (st->fetch_reject_h != 0) {
      uint32_t res_h = st->fetch_resolve_h;
      uint32_t rej_h = st->fetch_reject_h;
      st->fetch_resolve_h = 0;
      st->fetch_reject_h = 0;
      JSValue arg = JS_DupValue(ctx, reason);
      JSValue r = JS_Call(ctx, self->get_retained(rej_h), JS_UNDEFINED, 1, &arg);
      JS_FreeValue(ctx, arg);
      JS_FreeValue(ctx, r);
      self->release(res_h);
      self->release(rej_h);
    }

    auto reads = std::move(st->pending_reads);
    st->pending_reads.clear();
    for (auto& pr : reads) {
      if (pr.auto_release_flag && !(*pr.auto_release_flag)) {
        *pr.auto_release_flag = true;
        st->reader_locked = false;
      }
      JSValue arg = JS_DupValue(ctx, reason);
      JSValue r = JS_Call(ctx, self->get_retained(pr.reject_h), JS_UNDEFINED, 1, &arg);
      JS_FreeValue(ctx, arg);
      JS_FreeValue(ctx, r);
      self->release(pr.resolve_h);
      self->release(pr.reject_h);
    }

    if (st->consumer_reject_h != 0) {
      uint32_t res_h = st->consumer_resolve_h;
      uint32_t rej_h = st->consumer_reject_h;
      st->consumer_resolve_h = 0;
      st->consumer_reject_h = 0;
      JSValue arg = JS_DupValue(ctx, reason);
      JSValue r = JS_Call(ctx, self->get_retained(rej_h), JS_UNDEFINED, 1, &arg);
      JS_FreeValue(ctx, arg);
      JS_FreeValue(ctx, r);
      self->release(res_h);
      self->release(rej_h);
    }

    if (st->reader_closed_reject_h != 0) {
      uint32_t res_h = st->reader_closed_resolve_h;
      uint32_t rej_h = st->reader_closed_reject_h;
      st->reader_closed_resolve_h = 0;
      st->reader_closed_reject_h = 0;
      JSValue arg = JS_DupValue(ctx, reason);
      JSValue r = JS_Call(ctx, self->get_retained(rej_h), JS_UNDEFINED, 1, &arg);
      JS_FreeValue(ctx, arg);
      JS_FreeValue(ctx, r);
      self->release(res_h);
      self->release(rej_h);
    }
  }

  static void close_stream_cleanly(JsRuntime::Impl* self,
                                   const std::shared_ptr<StreamState>& st,
                                   bool cancel_transport) {
    if (st->phase == StreamState::Phase::Closed || st->phase == StreamState::Phase::Errored) {
      return;
    }
    JSContext* ctx = self->ctx;
    st->phase = StreamState::Phase::Closed;
    st->detach_signal(self);
    if (self->fetch_state) {
      self->fetch_state->active_fetches.erase(st->fetch_id);
    }
    if (cancel_transport && self->services.cancel_fetch) {
      self->services.cancel_fetch(st->fetch_id);
    }

    auto reads = std::move(st->pending_reads);
    st->pending_reads.clear();
    for (auto& pr : reads) {
      if (pr.auto_release_flag && !(*pr.auto_release_flag)) {
        *pr.auto_release_flag = true;
        st->reader_locked = false;
      }
      JSValue res_obj = make_read_result(ctx, true, JS_UNDEFINED);
      JSValue r = JS_Call(ctx, self->get_retained(pr.resolve_h), JS_UNDEFINED, 1, &res_obj);
      JS_FreeValue(ctx, r);
      JS_FreeValue(ctx, res_obj);
      self->release(pr.resolve_h);
      self->release(pr.reject_h);
    }

    if (st->reader_closed_resolve_h != 0) {
      uint32_t res_h = st->reader_closed_resolve_h;
      uint32_t rej_h = st->reader_closed_reject_h;
      st->reader_closed_resolve_h = 0;
      st->reader_closed_reject_h = 0;
      JSValue undef = JS_UNDEFINED;
      JSValue r = JS_Call(ctx, self->get_retained(res_h), JS_UNDEFINED, 1, &undef);
      JS_FreeValue(ctx, r);
      self->release(res_h);
      self->release(rej_h);
    }

    if (st->consumer_resolve_h != 0) {
      uint32_t res_h = st->consumer_resolve_h;
      uint32_t rej_h = st->consumer_reject_h;
      st->consumer_resolve_h = 0;
      st->consumer_reject_h = 0;
      auto buf = drain_chunks_to_buffer(*st);
      settle_whole_body_promise(
          ctx, st->consumer, buf, self->get_retained(res_h), self->get_retained(rej_h));
      self->release(res_h);
      self->release(rej_h);
    }
  }

  static void abort_stream(JsRuntime::Impl* self, const std::shared_ptr<StreamState>& st) {
    if (st->phase == StreamState::Phase::Closed || st->phase == StreamState::Phase::Errored) {
      return;
    }
    JSContext* ctx = self->ctx;
    JSValue reason = JS_UNDEFINED;
    if (st->signal_h != 0) {
      reason = self->abort_signal_reason(self->get_retained(st->signal_h));
      // trigger_abort already moved out native_callbacks; clear id and release handle.
      st->abort_cb_id = 0;
      self->release(st->signal_h);
    }
    if (JS_IsUndefined(reason)) {
      reason = make_error(ctx, "The operation was aborted.");
      JS_SetPropertyStr(ctx, reason, "name", JS_NewString(ctx, "AbortError"));
    }

    uint64_t fid = st->fetch_id;
    fail_stream(self, st, reason);
    JS_FreeValue(ctx, reason);

    if (self->services.cancel_fetch) {
      self->services.cancel_fetch(fid);
    }
  }

  // ---- FetchResponse prototype methods/getters ----
  static JSValue js_resp_ok(JSContext* ctx, JSValueConst this_val) {
    auto* obj = get_response(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    return JS_NewBool(ctx, obj->stream->head.ok ? 1 : 0);
  }

  static JSValue js_resp_status(JSContext* ctx, JSValueConst this_val) {
    auto* obj = get_response(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    return JS_NewInt32(ctx, obj->stream->head.status);
  }

  static JSValue js_resp_status_text(JSContext* ctx, JSValueConst this_val) {
    auto* obj = get_response(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    const auto& st = obj->stream->head.status_text;
    return JS_NewStringLen(ctx, st.data(), st.size());
  }

  static JSValue js_resp_headers(JSContext* ctx, JSValueConst this_val) {
    auto* obj = get_response(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    if (JS_IsUndefined(obj->cached_headers)) {
      JSValue hdrs = JS_NewObject(ctx);
      for (const auto& [k, v] : obj->stream->head.headers) {
        JS_SetPropertyStr(ctx, hdrs, k.c_str(), JS_NewStringLen(ctx, v.data(), v.size()));
      }
      obj->cached_headers = hdrs;
    }
    return JS_DupValue(ctx, obj->cached_headers);
  }

  static JSValue js_resp_body_used(JSContext* ctx, JSValueConst this_val) {
    auto* obj = get_response(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    return JS_NewBool(ctx, obj->stream->body_used ? 1 : 0);
  }

  static JSValue js_resp_body(JSContext* ctx, JSValueConst this_val) {
    auto* obj = get_response(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    if (JS_IsUndefined(obj->cached_body)) {
      auto* fs = from(ctx);
      obj->cached_body = fs->create_body_js(ctx, obj->stream);
      if (JS_IsException(obj->cached_body)) {
        obj->cached_body = JS_UNDEFINED;
        return JS_EXCEPTION;
      }
    }
    return JS_DupValue(ctx, obj->cached_body);
  }

  static JSValue consume_whole_body(JSContext* ctx,
                                    JSValueConst this_val,
                                    StreamState::ConsumerKind kind) {
    auto* obj = get_response(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    auto& st = obj->stream;

    if (st->body_used || st->reader_locked || st->consumer != StreamState::ConsumerKind::None) {
      JSValue err = make_type_error(ctx, "Body has already been consumed");
      JSValue p = make_rejected_promise(ctx, err);
      JS_FreeValue(ctx, err);
      return p;
    }

    st->body_used = true;
    st->consumer = kind;

    if (st->phase == StreamState::Phase::Errored) {
      return make_rejected_promise(ctx, self->get_retained(st->error_h));
    }

    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue p = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(p)) return p;

    if (st->phase == StreamState::Phase::Closed) {
      auto buf = drain_chunks_to_buffer(*st);
      settle_whole_body_promise(ctx, kind, buf, resolving[0], resolving[1]);
      JS_FreeValue(ctx, resolving[0]);
      JS_FreeValue(ctx, resolving[1]);
      return p;
    }

    st->consumer_resolve_h = self->retain(resolving[0]);
    st->consumer_reject_h = self->retain(resolving[1]);
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    return p;
  }

  static JSValue js_resp_text(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    return consume_whole_body(ctx, this_val, StreamState::ConsumerKind::Text);
  }

  static JSValue js_resp_json(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    return consume_whole_body(ctx, this_val, StreamState::ConsumerKind::Json);
  }

  static JSValue js_resp_array_buffer(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    return consume_whole_body(ctx, this_val, StreamState::ConsumerKind::ArrayBuffer);
  }

  static JSValue js_resp_bytes(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    return consume_whole_body(ctx, this_val, StreamState::ConsumerKind::Bytes);
  }

  // ---- FetchBodyStream prototype methods/getters ----
  static JSValue js_body_locked(JSContext* ctx, JSValueConst this_val) {
    auto* obj = get_body(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    return JS_NewBool(ctx, obj->stream->reader_locked ? 1 : 0);
  }

  static JSValue acquire_reader(JSContext* ctx, const std::shared_ptr<StreamState>& st) {
    auto* fs = from(ctx);
    if (st->reader_locked) {
      return JS_ThrowTypeError(ctx, "ReadableStream is already locked to a reader");
    }
    if (st->consumer != StreamState::ConsumerKind::None &&
        st->consumer != StreamState::ConsumerKind::Reader) {
      return JS_ThrowTypeError(ctx, "Body has already been consumed");
    }
    st->reader_locked = true;
    st->body_used = true;
    st->consumer = StreamState::ConsumerKind::Reader;
    return fs->create_reader_js(ctx, st);
  }

  static JSValue js_body_get_reader(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* obj = get_body(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    return acquire_reader(ctx, obj->stream);
  }

  static JSValue js_body_cancel(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* obj = get_body(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    auto& st = obj->stream;
    if (st->reader_locked) {
      JSValue err = make_type_error(ctx, "Cannot cancel a locked stream");
      JSValue p = make_rejected_promise(ctx, err);
      JS_FreeValue(ctx, err);
      return p;
    }
    st->body_used = true;
    st->chunks.clear();
    close_stream_cleanly(self, st, /*cancel_transport=*/true);
    return make_resolved_promise(ctx, JS_UNDEFINED);
  }

  static JSValue js_async_iter_next(JSContext* ctx,
                                    JSValueConst,
                                    int,
                                    JSValueConst*,
                                    int,
                                    JSValue* data) {
    return read_from_reader(ctx, data[0], /*auto_release_on_end=*/true);
  }

  static JSValue js_async_iter_return(JSContext* ctx,
                                      JSValueConst,
                                      int,
                                      JSValueConst*,
                                      int,
                                      JSValue* data) {
    auto* reader = get_reader(ctx, data[0]);
    if (reader && !(*reader->released)) {
      auto* self = JsRuntime::Impl::from_ctx(ctx);
      reader->stream->chunks.clear();
      close_stream_cleanly(self, reader->stream, /*cancel_transport=*/true);
      *reader->released = true;
      reader->stream->reader_locked = false;
    }
    JSValue done_obj = make_read_result(ctx, true, JS_UNDEFINED);
    JSValue p = make_resolved_promise(ctx, done_obj);
    JS_FreeValue(ctx, done_obj);
    return p;
  }

  static JSValue js_async_iter_self(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    return JS_DupValue(ctx, this_val);
  }

  static JSValue js_body_async_iterator(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* obj = get_body(ctx, this_val);
    if (!obj) return JS_EXCEPTION;
    JSValue reader = acquire_reader(ctx, obj->stream);
    if (JS_IsException(reader)) return reader;

    auto* fs = from(ctx);
    JSValue iter = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(
        ctx,
        iter,
        "next",
        JS_NewCFunctionData(ctx, &js_async_iter_next, 0, 0, 1, &reader),
        JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx,
        iter,
        "return",
        JS_NewCFunctionData(ctx, &js_async_iter_return, 0, 0, 1, &reader),
        JS_PROP_C_W_E);
    JS_DefinePropertyValue(
        ctx,
        iter,
        fs->async_iter_atom,
        JS_NewCFunction(ctx, &js_async_iter_self, "[Symbol.asyncIterator]", 0),
        JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, reader);
    return iter;
  }

  // ---- FetchReader prototype methods/getters ----
  static JSValue read_from_reader(JSContext* ctx,
                                  JSValueConst this_val,
                                  bool auto_release_on_end) {
    auto* reader = get_reader(ctx, this_val);
    if (!reader) return JS_EXCEPTION;
    if (*reader->released) {
      if (auto_release_on_end) {
        JSValue res_obj = make_read_result(ctx, true, JS_UNDEFINED);
        JSValue p = make_resolved_promise(ctx, res_obj);
        JS_FreeValue(ctx, res_obj);
        return p;
      }
      JSValue err = make_type_error(ctx, "Reader lock has been released");
      JSValue p = make_rejected_promise(ctx, err);
      JS_FreeValue(ctx, err);
      return p;
    }

    auto* self = JsRuntime::Impl::from_ctx(ctx);
    auto& st = reader->stream;

    if (!st->chunks.empty()) {
      auto bytes = std::move(st->chunks.front());
      st->chunks.pop_front();
      JSValue u8 = make_uint8_array_from_bytes(ctx, bytes.data(), bytes.size());
      JSValue res_obj = make_read_result(ctx, false, u8);
      JSValue p = make_resolved_promise(ctx, res_obj);
      JS_FreeValue(ctx, res_obj);
      return p;
    }

    if (st->phase == StreamState::Phase::Closed) {
      if (auto_release_on_end) {
        *reader->released = true;
        st->reader_locked = false;
      }
      JSValue res_obj = make_read_result(ctx, true, JS_UNDEFINED);
      JSValue p = make_resolved_promise(ctx, res_obj);
      JS_FreeValue(ctx, res_obj);
      return p;
    }

    if (st->phase == StreamState::Phase::Errored) {
      if (auto_release_on_end) {
        *reader->released = true;
        st->reader_locked = false;
      }
      return make_rejected_promise(ctx, self->get_retained(st->error_h));
    }

    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue p = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(p)) return p;
    st->pending_reads.push_back(StreamState::PendingRead{
        self->retain(resolving[0]),
        self->retain(resolving[1]),
        auto_release_on_end ? reader->released : nullptr,
    });
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    return p;
  }

  static JSValue js_reader_read(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    return read_from_reader(ctx, this_val, /*auto_release_on_end=*/false);
  }

  static JSValue js_reader_cancel(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* reader = get_reader(ctx, this_val);
    if (!reader) return JS_EXCEPTION;
    if (*reader->released) {
      JSValue err = make_type_error(ctx, "Reader lock has been released");
      JSValue p = make_rejected_promise(ctx, err);
      JS_FreeValue(ctx, err);
      return p;
    }
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    reader->stream->chunks.clear();
    close_stream_cleanly(self, reader->stream, /*cancel_transport=*/true);
    return make_resolved_promise(ctx, JS_UNDEFINED);
  }

  static JSValue js_reader_release_lock(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* reader = get_reader(ctx, this_val);
    if (!reader) return JS_EXCEPTION;
    if (*reader->released) return JS_UNDEFINED;
    auto& st = reader->stream;
    if (!st->pending_reads.empty()) {
      return JS_ThrowTypeError(ctx, "Cannot release lock while read requests are pending");
    }
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    *reader->released = true;
    st->reader_locked = false;
    if (st->reader_closed_reject_h != 0) {
      uint32_t res_h = st->reader_closed_resolve_h;
      uint32_t rej_h = st->reader_closed_reject_h;
      st->reader_closed_resolve_h = 0;
      st->reader_closed_reject_h = 0;
      JSValue err = make_type_error(ctx, "Reader lock has been released");
      JSValue r = JS_Call(ctx, self->get_retained(rej_h), JS_UNDEFINED, 1, &err);
      JS_FreeValue(ctx, r);
      JS_FreeValue(ctx, err);
      self->release(res_h);
      self->release(rej_h);
    }
    return JS_UNDEFINED;
  }

  static JSValue js_reader_closed(JSContext* ctx, JSValueConst this_val) {
    auto* reader = get_reader(ctx, this_val);
    if (!reader) return JS_EXCEPTION;
    if (!JS_IsUndefined(reader->cached_closed)) {
      return JS_DupValue(ctx, reader->cached_closed);
    }
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    auto& st = reader->stream;
    if (*reader->released) {
      JSValue err = make_type_error(ctx, "Reader lock has been released");
      reader->cached_closed = make_rejected_promise(ctx, err);
      JS_FreeValue(ctx, err);
      return JS_DupValue(ctx, reader->cached_closed);
    }
    if (st->phase == StreamState::Phase::Closed) {
      reader->cached_closed = make_resolved_promise(ctx, JS_UNDEFINED);
      return JS_DupValue(ctx, reader->cached_closed);
    }
    if (st->phase == StreamState::Phase::Errored) {
      reader->cached_closed = make_rejected_promise(ctx, self->get_retained(st->error_h));
      return JS_DupValue(ctx, reader->cached_closed);
    }

    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue p = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(p)) return p;
    reader->cached_closed = p;
    st->reader_closed_resolve_h = self->retain(resolving[0]);
    st->reader_closed_reject_h = self->retain(resolving[1]);
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    return JS_DupValue(ctx, reader->cached_closed);
  }

  // ---- global fetch(url, init?) ----
  static JSValue js_fetch(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    auto* self = JsRuntime::Impl::from_ctx(ctx);
    auto* fs = self->fetch_state.get();
    if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0]) ||
        (!JS_IsString(argv[0]) && !JS_IsObject(argv[0]))) {
      return JS_ThrowTypeError(ctx, "fetch expects a URL string or URL object");
    }

    HttpRequest req;
    req.url = js_to_std_string(ctx, argv[0]);

    JSValue signal_val = JS_UNDEFINED;
    bool has_signal = false;

    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
      if (!JS_IsObject(argv[1])) {
        JSValue err = make_type_error(ctx, "fetch init must be an object");
        JSValue p = make_rejected_promise(ctx, err);
        JS_FreeValue(ctx, err);
        return p;
      }

      JSValue m = JS_GetPropertyStr(ctx, argv[1], "method");
      if (JS_IsException(m)) return JS_EXCEPTION;
      if (JS_IsString(m)) req.method = js_to_std_string(ctx, m);
      JS_FreeValue(ctx, m);

      JSValue b = JS_GetPropertyStr(ctx, argv[1], "body");
      if (JS_IsException(b)) return JS_EXCEPTION;
      if (JS_IsString(b)) req.body = js_to_std_string(ctx, b);
      JS_FreeValue(ctx, b);

      JSValue h = JS_GetPropertyStr(ctx, argv[1], "headers");
      if (JS_IsException(h)) return JS_EXCEPTION;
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

      JSValue sig = JS_GetPropertyStr(ctx, argv[1], "signal");
      if (JS_IsException(sig)) return JS_EXCEPTION;
      if (!JS_IsUndefined(sig) && !JS_IsNull(sig)) {
        if (!self->is_abort_signal(sig)) {
          JS_FreeValue(ctx, sig);
          JSValue err = make_type_error(ctx, "fetch init.signal must be an AbortSignal");
          JSValue p = make_rejected_promise(ctx, err);
          JS_FreeValue(ctx, err);
          return p;
        }
        if (self->abort_signal_is_aborted(sig)) {
          JSValue reason = self->abort_signal_reason(sig);
          JS_FreeValue(ctx, sig);
          JSValue p = make_rejected_promise(ctx, reason);
          JS_FreeValue(ctx, reason);
          return p;
        }
        signal_val = sig;
        has_signal = true;
      } else {
        JS_FreeValue(ctx, sig);
      }
    }

    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) {
      JS_FreeValue(ctx, signal_val);
      return promise;
    }

    uint64_t fid = self->next_promise_id++;
    auto st = std::make_shared<StreamState>();
    st->fetch_id = fid;
    st->impl_ref = fs->impl_ref;
    st->fetch_resolve_h = self->retain(resolving[0]);
    st->fetch_reject_h = self->retain(resolving[1]);
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);

    fs->active_fetches[fid] = st;

    if (has_signal) {
      st->signal_h = self->retain(signal_val);
      std::weak_ptr<StreamState> weak_st = st;
      auto impl_ref = fs->impl_ref;
      st->abort_cb_id = self->attach_abort_callback(signal_val, [weak_st, impl_ref]() {
        if (!impl_ref || !(*impl_ref)) return;
        if (auto locked = weak_st.lock()) {
          abort_stream(*impl_ref, locked);
        }
      });
      JS_FreeValue(ctx, signal_val);
    }

    if (self->services.start_fetch) {
      self->services.start_fetch(fid, std::move(req));
    } else {
      JSValue err = make_error(ctx, "fetch transport unavailable");
      fail_stream(self, st, err);
      JS_FreeValue(ctx, err);
    }
    return promise;
  }
};

void JsRuntime::Impl::FetchStateDeleter::operator()(FetchState* p) const noexcept {
  delete p;
}

void JsRuntime::Impl::init_fetch_api(JSValueConst global) {
  fetch_state.reset(new FetchState());
  fetch_state->impl_ref = std::make_shared<JsRuntime::Impl*>(this);

  // Symbol.asyncIterator atom
  {
    JSValue sym_ctor = JS_GetPropertyStr(ctx, global, "Symbol");
    JSValue sym_ai = JS_GetPropertyStr(ctx, sym_ctor, "asyncIterator");
    fetch_state->async_iter_atom = JS_ValueToAtom(ctx, sym_ai);
    JS_FreeValue(ctx, sym_ai);
    JS_FreeValue(ctx, sym_ctor);
  }

  // FetchResponse class
  JS_NewClassID(rt, &fetch_state->response_class_id);
  JSClassDef resp_def{};
  resp_def.class_name = "Response";
  resp_def.finalizer = &FetchState::response_finalizer;
  resp_def.gc_mark = &FetchState::response_gc_mark;
  JS_NewClass(rt, fetch_state->response_class_id, &resp_def);

  JSValue resp_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry resp_proto_funcs[] = {
      JS_CGETSET_DEF("ok", FetchState::js_resp_ok, nullptr),
      JS_CGETSET_DEF("status", FetchState::js_resp_status, nullptr),
      JS_CGETSET_DEF("statusText", FetchState::js_resp_status_text, nullptr),
      JS_CGETSET_DEF("headers", FetchState::js_resp_headers, nullptr),
      JS_CGETSET_DEF("bodyUsed", FetchState::js_resp_body_used, nullptr),
      JS_CGETSET_DEF("body", FetchState::js_resp_body, nullptr),
      JS_CFUNC_DEF("text", 0, FetchState::js_resp_text),
      JS_CFUNC_DEF("json", 0, FetchState::js_resp_json),
      JS_CFUNC_DEF("arrayBuffer", 0, FetchState::js_resp_array_buffer),
      JS_CFUNC_DEF("bytes", 0, FetchState::js_resp_bytes),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Response", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, resp_proto, resp_proto_funcs, static_cast<int>(std::size(resp_proto_funcs)));
  JS_SetClassProto(ctx, fetch_state->response_class_id, resp_proto);

  // FetchBodyStream class
  JS_NewClassID(rt, &fetch_state->body_class_id);
  JSClassDef body_def{};
  body_def.class_name = "ReadableStream";
  body_def.finalizer = &FetchState::body_finalizer;
  JS_NewClass(rt, fetch_state->body_class_id, &body_def);

  JSValue body_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry body_proto_funcs[] = {
      JS_CGETSET_DEF("locked", FetchState::js_body_locked, nullptr),
      JS_CFUNC_DEF("getReader", 0, FetchState::js_body_get_reader),
      JS_CFUNC_DEF("cancel", 1, FetchState::js_body_cancel),
      JS_PROP_STRING_DEF("[Symbol.toStringTag]", "ReadableStream", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, body_proto, body_proto_funcs, static_cast<int>(std::size(body_proto_funcs)));
  JS_DefinePropertyValue(
      ctx,
      body_proto,
      fetch_state->async_iter_atom,
      JS_NewCFunction(ctx, &FetchState::js_body_async_iterator, "[Symbol.asyncIterator]", 0),
      JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
  JS_SetClassProto(ctx, fetch_state->body_class_id, body_proto);

  // FetchReader class
  JS_NewClassID(rt, &fetch_state->reader_class_id);
  JSClassDef reader_def{};
  reader_def.class_name = "ReadableStreamDefaultReader";
  reader_def.finalizer = &FetchState::reader_finalizer;
  reader_def.gc_mark = &FetchState::reader_gc_mark;
  JS_NewClass(rt, fetch_state->reader_class_id, &reader_def);

  JSValue reader_proto = JS_NewObject(ctx);
  static const JSCFunctionListEntry reader_proto_funcs[] = {
      JS_CGETSET_DEF("closed", FetchState::js_reader_closed, nullptr),
      JS_CFUNC_DEF("read", 0, FetchState::js_reader_read),
      JS_CFUNC_DEF("cancel", 1, FetchState::js_reader_cancel),
      JS_CFUNC_DEF("releaseLock", 0, FetchState::js_reader_release_lock),
      JS_PROP_STRING_DEF(
          "[Symbol.toStringTag]", "ReadableStreamDefaultReader", JS_PROP_CONFIGURABLE),
  };
  JS_SetPropertyFunctionList(
      ctx, reader_proto, reader_proto_funcs, static_cast<int>(std::size(reader_proto_funcs)));
  JS_SetClassProto(ctx, fetch_state->reader_class_id, reader_proto);

  // Global fetch()
  JS_DefinePropertyValueStr(
      ctx, global, "fetch", JS_NewCFunction(ctx, &FetchState::js_fetch, "fetch", 2), JS_PROP_C_W_E);
}

void JsRuntime::Impl::shutdown_fetch_api() {
  if (!fetch_state) return;
  auto active = std::move(fetch_state->active_fetches);
  fetch_state->active_fetches.clear();
  for (auto& [fid, st] : active) {
    if (st) {
      st->detach_signal(this);
      if (services.cancel_fetch) {
        services.cancel_fetch(fid);
      }
    }
  }
  if (fetch_state->impl_ref) {
    *fetch_state->impl_ref = nullptr;
  }
  if (fetch_state->async_iter_atom != JS_ATOM_NULL) {
    JS_FreeAtom(ctx, fetch_state->async_iter_atom);
    fetch_state->async_iter_atom = JS_ATOM_NULL;
  }
}

void JsRuntime::Impl::fetch_headers_internal(uint64_t fetch_id, const HttpResponseHead& head) {
  if (!fetch_state) return;
  auto it = fetch_state->active_fetches.find(fetch_id);
  if (it == fetch_state->active_fetches.end()) return;
  auto st = it->second;
  if (st->phase != FetchState::StreamState::Phase::PendingHeaders) return;

  st->head = head;
  st->phase = FetchState::StreamState::Phase::Streaming;

  if (st->fetch_resolve_h != 0) {
    uint32_t res_h = st->fetch_resolve_h;
    uint32_t rej_h = st->fetch_reject_h;
    st->fetch_resolve_h = 0;
    st->fetch_reject_h = 0;

    JSValue resp_obj = fetch_state->create_response_js(ctx, st);
    JSValue r = JS_Call(ctx, get_retained(res_h), JS_UNDEFINED, 1, &resp_obj);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, resp_obj);
    release(res_h);
    release(rej_h);
  }
}

void JsRuntime::Impl::fetch_chunk_internal(uint64_t fetch_id, std::span<const uint8_t> chunk) {
  if (!fetch_state || chunk.empty()) return;
  auto it = fetch_state->active_fetches.find(fetch_id);
  if (it == fetch_state->active_fetches.end()) return;
  auto st = it->second;
  if (st->phase != FetchState::StreamState::Phase::Streaming) return;

  if (!st->pending_reads.empty()) {
    auto pr = st->pending_reads.front();
    st->pending_reads.pop_front();
    JSValue u8 = make_uint8_array_from_bytes(ctx, chunk.data(), chunk.size());
    JSValue res_obj = make_read_result(ctx, false, u8);
    JSValue r = JS_Call(ctx, get_retained(pr.resolve_h), JS_UNDEFINED, 1, &res_obj);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, res_obj);
    release(pr.resolve_h);
    release(pr.reject_h);
    return;
  }

  st->chunks.emplace_back(chunk.begin(), chunk.end());
}

void JsRuntime::Impl::fetch_end_internal(uint64_t fetch_id, std::string_view error) {
  if (!fetch_state) return;
  auto it = fetch_state->active_fetches.find(fetch_id);
  if (it == fetch_state->active_fetches.end()) return;
  auto st = it->second;
  fetch_state->active_fetches.erase(it);

  if (!error.empty()) {
    JSValue err = make_error(ctx, error);
    FetchState::fail_stream(this, st, err);
    JS_FreeValue(ctx, err);
    return;
  }

  if (st->phase == FetchState::StreamState::Phase::PendingHeaders) {
    JSValue err = make_error(ctx, "empty HTTP response");
    FetchState::fail_stream(this, st, err);
    JS_FreeValue(ctx, err);
    return;
  }

  FetchState::close_stream_cleanly(this, st, /*cancel_transport=*/false);
}

void JsRuntime::Impl::settle_fetch_internal(uint64_t fetch_id, const HttpResponse& response) {
  if (!response.error.empty()) {
    fetch_end_internal(fetch_id, response.error);
    return;
  }
  HttpResponseHead head;
  head.ok = response.ok;
  head.status = response.status;
  head.status_text = response.status_text;
  head.headers = response.headers;
  fetch_headers_internal(fetch_id, head);
  if (!response.body.empty()) {
    fetch_chunk_internal(
        fetch_id,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(response.body.data()),
                                 response.body.size()));
  }
  fetch_end_internal(fetch_id, {});
}

}  // namespace cppsh
