#include "runtime_impl.hpp"

namespace cppsh {

namespace {

std::vector<std::string> parse_string_array(JSContext* ctx, JSValueConst arr) {
  std::vector<std::string> out;
  if (!JS_IsArray(arr)) return out;
  JSValue len_v = JS_GetPropertyStr(ctx, arr, "length");
  uint32_t len = 0;
  if (JS_ToUint32(ctx, &len, len_v) == 0) {
    out.reserve(len);
    for (uint32_t i = 0; i < len; ++i) {
      JSValue item = JS_GetPropertyUint32(ctx, arr, i);
      if (JS_IsString(item)) {
        out.push_back(js_to_std_string(ctx, item));
      }
      JS_FreeValue(ctx, item);
    }
  }
  JS_FreeValue(ctx, len_v);
  return out;
}

std::vector<FileDialogFilter> parse_dialog_filters(JSContext* ctx, JSValueConst arr) {
  std::vector<FileDialogFilter> out;
  if (!JS_IsArray(arr)) return out;
  JSValue len_v = JS_GetPropertyStr(ctx, arr, "length");
  uint32_t len = 0;
  if (JS_ToUint32(ctx, &len, len_v) == 0) {
    out.reserve(len);
    for (uint32_t i = 0; i < len; ++i) {
      JSValue item = JS_GetPropertyUint32(ctx, arr, i);
      if (JS_IsObject(item) && !JS_IsNull(item)) {
        FileDialogFilter f;
        JSValue name_v = JS_GetPropertyStr(ctx, item, "name");
        if (JS_IsString(name_v)) f.name = js_to_std_string(ctx, name_v);
        JS_FreeValue(ctx, name_v);

        JSValue exts_v = JS_GetPropertyStr(ctx, item, "extensions");
        f.extensions = parse_string_array(ctx, exts_v);
        JS_FreeValue(ctx, exts_v);

        JSValue mimes_v = JS_GetPropertyStr(ctx, item, "mimeTypes");
        f.mime_types = parse_string_array(ctx, mimes_v);
        JS_FreeValue(ctx, mimes_v);

        out.push_back(std::move(f));
      }
      JS_FreeValue(ctx, item);
    }
  }
  JS_FreeValue(ctx, len_v);
  return out;
}

bool parse_window_action_name(std::string_view name, WindowAction& out) noexcept {
  if (name == "maximize") {
    out = WindowAction::Maximize;
    return true;
  }
  if (name == "unmaximize") {
    out = WindowAction::Unmaximize;
    return true;
  }
  if (name == "minimize") {
    out = WindowAction::Minimize;
    return true;
  }
  if (name == "fullscreen") {
    out = WindowAction::Fullscreen;
    return true;
  }
  if (name == "unfullscreen") {
    out = WindowAction::Unfullscreen;
    return true;
  }
  if (name == "requestAttention") {
    out = WindowAction::RequestAttention;
    return true;
  }
  if (name == "close") {
    out = WindowAction::Close;
    return true;
  }
  return false;
}

bool extract_binary_bytes(JSContext* ctx, JSValueConst val, std::vector<uint8_t>& out) {
  size_t ab_size = 0;
  if (uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, val)) {
    out.assign(ptr, ptr + ab_size);
    return true;
  }
  size_t byte_offset = 0;
  size_t byte_length = 0;
  size_t bpe = 0;
  JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &byte_offset, &byte_length, &bpe);
  if (!JS_IsException(ab)) {
    uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, ab);
    bool ok = false;
    if (ptr && byte_offset + byte_length <= ab_size) {
      out.assign(ptr + byte_offset, ptr + byte_offset + byte_length);
      ok = true;
    }
    JS_FreeValue(ctx, ab);
    return ok;
  }
  // Clear pending TypeError from JS_GetTypedArrayBuffer when val is not a typed array.
  JS_FreeValue(ctx, JS_GetException(ctx));
  return false;
}

}  // namespace

void JsRuntime::Impl::settle_desktop_promise_internal(uint64_t promise_id,
                                                      const DesktopAsyncResult& result) {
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

  auto reject_err = [&](const std::string& message) {
    JSValue err = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, err, "message", JS_NewStringLen(ctx, message.data(), message.size()));
    JSValue r = JS_Call(ctx, get_retained(rej_h), JS_UNDEFINED, 1, &err);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, err);
  };

  auto resolve_val = [&](JSValue val) {
    JSValue r = JS_Call(ctx, get_retained(res_h), JS_UNDEFINED, 1, &val);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, val);
  };

  if (const auto* vr = std::get_if<DesktopVoidResult>(&result)) {
    if (!vr->ok) {
      reject_err(vr->error);
    } else if (copy_text.has_value()) {
      resolve_val(JS_NewStringLen(ctx, copy_text->data(), copy_text->size()));
    } else {
      resolve_val(JS_UNDEFINED);
    }
  } else if (const auto* sr = std::get_if<DesktopStringResult>(&result)) {
    if (!sr->ok) {
      reject_err(sr->error);
    } else {
      resolve_val(JS_NewStringLen(ctx, sr->value.data(), sr->value.size()));
    }
  } else if (const auto* pr = std::get_if<DesktopPathsResult>(&result)) {
    if (!pr->ok) {
      reject_err(pr->error);
    } else if (pr->cancelled) {
      resolve_val(JS_NULL);
    } else {
      JSValue arr = JS_NewArray(ctx);
      for (uint32_t i = 0; i < pr->paths.size(); ++i) {
        JS_SetPropertyUint32(
            ctx,
            arr,
            i,
            JS_NewStringLen(ctx, pr->paths[i].data(), pr->paths[i].size()));
      }
      resolve_val(arr);
    }
  } else if (const auto* sp = std::get_if<DesktopPathResult>(&result)) {
    if (!sp->ok) {
      reject_err(sp->error);
    } else if (sp->cancelled || !sp->path.has_value()) {
      resolve_val(JS_NULL);
    } else {
      resolve_val(JS_NewStringLen(ctx, sp->path->data(), sp->path->size()));
    }
  } else if (const auto* ir = std::get_if<DesktopImageResult>(&result)) {
    if (!ir->ok) {
      reject_err(ir->error);
    } else if (!ir->image.has_value()) {
      resolve_val(JS_NULL);
    } else {
      const auto& img = *ir->image;
      JSValue obj = JS_NewObject(ctx);
      JSValue data = img.bytes.empty()
                         ? JS_NewUint8ArrayCopy(ctx, nullptr, 0)
                         : JS_NewUint8ArrayCopy(ctx, img.bytes.data(), img.bytes.size());
      JS_DefinePropertyValueStr(ctx, obj, "data", data, JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(
          ctx,
          obj,
          "mimeType",
          JS_NewStringLen(ctx, img.mime_type.data(), img.mime_type.size()),
          JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(ctx, obj, "width", JS_NewInt32(ctx, img.width), JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(ctx, obj, "height", JS_NewInt32(ctx, img.height), JS_PROP_C_W_E);
      resolve_val(obj);
    }
  }

  release(res_h);
  release(rej_h);
}

JSValue JsRuntime::Impl::js_clipboard_write_image(JSContext* ctx,
                                                  JSValueConst /*this_val*/,
                                                  int argc,
                                                  JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || JS_IsNull(argv[0]) || JS_IsUndefined(argv[0])) {
    return JS_ThrowTypeError(ctx, "Clipboard.writeImage expects a Uint8Array, ArrayBuffer, or { data }");
  }

  ClipboardImage img;
  bool got_bytes = extract_binary_bytes(ctx, argv[0], img.bytes);
  if (!got_bytes && JS_IsObject(argv[0])) {
    JSValue data_v = JS_GetPropertyStr(ctx, argv[0], "data");
    got_bytes = extract_binary_bytes(ctx, data_v, img.bytes);
    JS_FreeValue(ctx, data_v);

    JSValue mime_v = JS_GetPropertyStr(ctx, argv[0], "mimeType");
    if (JS_IsString(mime_v)) img.mime_type = js_to_std_string(ctx, mime_v);
    JS_FreeValue(ctx, mime_v);

    JSValue w_v = JS_GetPropertyStr(ctx, argv[0], "width");
    if (JS_IsNumber(w_v)) JS_ToInt32(ctx, &img.width, w_v);
    JS_FreeValue(ctx, w_v);

    JSValue h_v = JS_GetPropertyStr(ctx, argv[0], "height");
    if (JS_IsNumber(h_v)) JS_ToInt32(ctx, &img.height, h_v);
    JS_FreeValue(ctx, h_v);
  }

  if (!got_bytes) {
    return JS_ThrowTypeError(ctx, "Clipboard.writeImage expects binary image bytes");
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.clipboard_write_image) {
    self->services.clipboard_write_image(pid, std::move(img));
  } else {
    self->settle_desktop_promise_internal(pid, DesktopVoidResult::success());
  }
  return promise;
}

JSValue JsRuntime::Impl::js_clipboard_read_image(JSContext* ctx,
                                                 JSValueConst /*this_val*/,
                                                 int /*argc*/,
                                                 JSValueConst* /*argv*/) {
  auto* self = from_ctx(ctx);
  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.clipboard_read_image) {
    self->services.clipboard_read_image(pid);
  } else {
    self->settle_desktop_promise_internal(pid, DesktopImageResult::empty());
  }
  return promise;
}

JSValue JsRuntime::Impl::js_desktop_open_file_dialog(JSContext* ctx,
                                                     JSValueConst /*this_val*/,
                                                     int argc,
                                                     JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  OpenFileDialogOptions opts;
  if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
    JSValue v = JS_GetPropertyStr(ctx, argv[0], "title");
    if (JS_IsString(v)) opts.title = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "defaultPath");
    if (JS_IsString(v)) opts.default_path = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "acceptLabel");
    if (JS_IsString(v)) opts.accept_label = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "multiple");
    if (!JS_IsUndefined(v)) opts.multiple = JS_ToBool(ctx, v) > 0;
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "filters");
    opts.filters = parse_dialog_filters(ctx, v);
    JS_FreeValue(ctx, v);
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.open_file_dialog) {
    self->services.open_file_dialog(pid, std::move(opts));
  } else {
    self->settle_desktop_promise_internal(
        pid, DesktopPathsResult::fail("openFileDialog desktop service unavailable"));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_desktop_open_folder_dialog(JSContext* ctx,
                                                       JSValueConst /*this_val*/,
                                                       int argc,
                                                       JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  OpenFolderDialogOptions opts;
  if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
    JSValue v = JS_GetPropertyStr(ctx, argv[0], "title");
    if (JS_IsString(v)) opts.title = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "defaultPath");
    if (JS_IsString(v)) opts.default_path = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "acceptLabel");
    if (JS_IsString(v)) opts.accept_label = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "multiple");
    if (!JS_IsUndefined(v)) opts.multiple = JS_ToBool(ctx, v) > 0;
    JS_FreeValue(ctx, v);
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.open_folder_dialog) {
    self->services.open_folder_dialog(pid, std::move(opts));
  } else {
    self->settle_desktop_promise_internal(
        pid, DesktopPathsResult::fail("openFolderDialog desktop service unavailable"));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_desktop_save_file_dialog(JSContext* ctx,
                                                     JSValueConst /*this_val*/,
                                                     int argc,
                                                     JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  SaveFileDialogOptions opts;
  if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
    JSValue v = JS_GetPropertyStr(ctx, argv[0], "title");
    if (JS_IsString(v)) opts.title = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "defaultPath");
    if (JS_IsString(v)) opts.default_path = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "defaultName");
    if (JS_IsString(v)) opts.default_name = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "acceptLabel");
    if (JS_IsString(v)) opts.accept_label = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "filters");
    opts.filters = parse_dialog_filters(ctx, v);
    JS_FreeValue(ctx, v);
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.save_file_dialog) {
    self->services.save_file_dialog(pid, std::move(opts));
  } else {
    self->settle_desktop_promise_internal(
        pid, DesktopPathResult::fail("saveFileDialog desktop service unavailable"));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_desktop_open_external(JSContext* ctx,
                                                  JSValueConst /*this_val*/,
                                                  int argc,
                                                  JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsString(argv[0])) {
    return JS_ThrowTypeError(ctx, "openExternal expects a URI string");
  }
  std::string uri = js_to_std_string(ctx, argv[0]);

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.open_external) {
    self->services.open_external(pid, std::move(uri));
  } else {
    self->settle_desktop_promise_internal(
        pid, DesktopVoidResult::fail("openExternal desktop service unavailable"));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_desktop_notify(JSContext* ctx,
                                           JSValueConst /*this_val*/,
                                           int argc,
                                           JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  NotificationOptions opts;
  if (argc >= 1 && JS_IsString(argv[0])) {
    opts.title = js_to_std_string(ctx, argv[0]);
    if (argc >= 2 && JS_IsString(argv[1])) {
      opts.body = js_to_std_string(ctx, argv[1]);
    }
  } else if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
    JSValue v = JS_GetPropertyStr(ctx, argv[0], "id");
    if (JS_IsString(v)) opts.id = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "title");
    if (JS_IsString(v)) opts.title = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "body");
    if (JS_IsString(v)) opts.body = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "icon");
    if (JS_IsString(v)) opts.icon = js_to_std_string(ctx, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[0], "priority");
    if (JS_IsString(v)) {
      std::string p = js_to_std_string(ctx, v);
      if (p == "low") opts.priority = NotificationPriority::Low;
      else if (p == "high") opts.priority = NotificationPriority::High;
      else if (p == "urgent") opts.priority = NotificationPriority::Urgent;
      else opts.priority = NotificationPriority::Normal;
    }
    JS_FreeValue(ctx, v);
  } else {
    return JS_ThrowTypeError(ctx, "notify expects options object or (title, body?)");
  }

  uint64_t pid = 0;
  JSValue promise = self->create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (self->services.notify) {
    self->services.notify(pid, std::move(opts));
  } else {
    self->settle_desktop_promise_internal(
        pid, DesktopVoidResult::fail("notify desktop service unavailable"));
  }
  return promise;
}

JSValue JsRuntime::Impl::dispatch_window_action_js(WindowAction action,
                                                   int target_argc,
                                                   JSValueConst* target_argv) {
  WindowActionRequest req;
  req.action = action;

  if (target_argc >= 1 && !JS_IsUndefined(target_argv[0]) && !JS_IsNull(target_argv[0])) {
    if (JS_IsString(target_argv[0])) {
      req.window_id = js_to_std_string(ctx, target_argv[0]);
    } else if (NodeId nid = unwrap_node(target_argv[0]); nid != kInvalidNodeId) {
      req.node_id = nid;
      if (auto wit = window_props.find(nid); wit != window_props.end()) {
        req.window_id = wit->second.id;
      }
    }
  }

  uint64_t pid = 0;
  JSValue promise = create_tracked_promise(pid);
  if (JS_IsException(promise)) return promise;

  if (services.window_action) {
    services.window_action(pid, std::move(req));
  } else {
    settle_desktop_promise_internal(
        pid, DesktopVoidResult::fail("windowAction desktop service unavailable"));
  }
  return promise;
}

JSValue JsRuntime::Impl::js_desktop_window_action_magic(JSContext* ctx,
                                                        JSValueConst /*this_val*/,
                                                        int argc,
                                                        JSValueConst* argv,
                                                        int magic) {
  auto* self = from_ctx(ctx);
  return self->dispatch_window_action_js(static_cast<WindowAction>(magic), argc, argv);
}

JSValue JsRuntime::Impl::js_desktop_window_action(JSContext* ctx,
                                                  JSValueConst /*this_val*/,
                                                  int argc,
                                                  JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  if (argc < 1 || !JS_IsString(argv[0])) {
    return JS_ThrowTypeError(ctx, "windowAction expects an action name string");
  }
  std::string name = js_to_std_string(ctx, argv[0]);
  WindowAction action = WindowAction::RequestAttention;
  if (!parse_window_action_name(name, action)) {
    return JS_ThrowRangeError(ctx, "unknown window action: %s", name.c_str());
  }
  return self->dispatch_window_action_js(action, argc - 1, argc > 1 ? argv + 1 : nullptr);
}

int JsRuntime::Impl::init_mod_desktop(JSContext* ctx, JSModuleDef* m) {
  JS_SetModuleExport(ctx,
                     m,
                     "Window",
                     JS_NewCFunctionMagic(ctx,
                                          &Impl::js_host_component,
                                          "Window",
                                          1,
                                          JS_CFUNC_generic_magic,
                                          static_cast<int>(Tag::Window)));
  JS_SetModuleExport(ctx,
                     m,
                     "openFileDialog",
                     JS_NewCFunction(ctx, &Impl::js_desktop_open_file_dialog, "openFileDialog", 1));
  JS_SetModuleExport(
      ctx,
      m,
      "openFolderDialog",
      JS_NewCFunction(ctx, &Impl::js_desktop_open_folder_dialog, "openFolderDialog", 1));
  JS_SetModuleExport(ctx,
                     m,
                     "saveFileDialog",
                     JS_NewCFunction(ctx, &Impl::js_desktop_save_file_dialog, "saveFileDialog", 1));
  JS_SetModuleExport(ctx,
                     m,
                     "openExternal",
                     JS_NewCFunction(ctx, &Impl::js_desktop_open_external, "openExternal", 1));
  JS_SetModuleExport(
      ctx, m, "notify", JS_NewCFunction(ctx, &Impl::js_desktop_notify, "notify", 2));

  auto export_win_action = [&](const char* name, WindowAction act) {
    JS_SetModuleExport(ctx,
                       m,
                       name,
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_desktop_window_action_magic,
                                            name,
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(act)));
  };
  export_win_action("maximizeWindow", WindowAction::Maximize);
  export_win_action("unmaximizeWindow", WindowAction::Unmaximize);
  export_win_action("minimizeWindow", WindowAction::Minimize);
  export_win_action("fullscreenWindow", WindowAction::Fullscreen);
  export_win_action("unfullscreenWindow", WindowAction::Unfullscreen);
  export_win_action("requestAttention", WindowAction::RequestAttention);

  JS_SetModuleExport(
      ctx, m, "windowAction", JS_NewCFunction(ctx, &Impl::js_desktop_window_action, "windowAction", 2));
  return 0;
}

}  // namespace cppsh
