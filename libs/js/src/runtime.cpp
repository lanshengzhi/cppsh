#include "runtime_impl.hpp"

namespace cppsh {

// ---- GC mark callback ----
void JsRuntime::Impl::gc_root_mark(JSRuntime* rt, JSValueConst /*val*/, JS_MarkFunc* mark_func) {
  auto* self = static_cast<Impl*>(JS_GetRuntimeOpaque(rt));
  if (!self) return;
  for (JSValueConst v : self->signal_values) {
    if (!JS_IsUndefined(v)) JS_MarkValue(rt, v, mark_func);
  }
  for (JSValueConst v : self->retained) {
    if (!JS_IsUndefined(v)) JS_MarkValue(rt, v, mark_func);
  }
}

void JsRuntime::Impl::node_finalizer(JSRuntime* /*rt*/, JSValue /*val*/) {}

JSValue JsRuntime::Impl::js_node_focus(JSContext* ctx,
                                       JSValueConst this_val,
                                       int /*argc*/,
                                       JSValueConst* /*argv*/) {
  auto* self = from_ctx(ctx);
  NodeId id = self->unwrap_node(this_val);
  if (id == kInvalidNodeId || !self->has_node_tag(id)) {
    return JS_UNDEFINED;
  }
  self->set_focus_internal(id, /*emit_op=*/true, /*report_errors=*/true);
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_node_blur(JSContext* ctx,
                                      JSValueConst this_val,
                                      int /*argc*/,
                                      JSValueConst* /*argv*/) {
  auto* self = from_ctx(ctx);
  NodeId id = self->unwrap_node(this_val);
  if (id == kInvalidNodeId || self->focused_node != id) {
    return JS_UNDEFINED;
  }
  self->set_focus_internal(kInvalidNodeId, /*emit_op=*/true, /*report_errors=*/true);
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_node_get_caret_rect(JSContext* ctx,
                                                JSValueConst this_val,
                                                int /*argc*/,
                                                JSValueConst* /*argv*/) {
  auto* self = from_ctx(ctx);
  if (!self || !self->services.query_caret_rect) return JS_NULL;
  NodeId id = self->unwrap_node(this_val);
  if (id == kInvalidNodeId || !self->has_node_tag(id)) return JS_NULL;
  const InputProps* latest = nullptr;
  if (auto it = self->input_props.find(id); it != self->input_props.end()) {
    latest = &it->second;
  }
  auto rect = self->services.query_caret_rect(id, latest);
  if (!rect.has_value()) return JS_NULL;

  JSValue obj = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(ctx, obj, "x", JS_NewFloat64(ctx, rect->x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, obj, "y", JS_NewFloat64(ctx, rect->y), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, obj, "width", JS_NewFloat64(ctx, rect->width), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, obj, "height", JS_NewFloat64(ctx, rect->height), JS_PROP_C_W_E);
  return obj;
}

JsEvalResult JsRuntime::Impl::set_focus_internal(NodeId target_id,
                                                 bool emit_op,
                                                 bool report_errors) {
  if (target_id != kInvalidNodeId && !has_node_tag(target_id)) {
    return JsEvalResult{true, {}, false};
  }
  if (target_id == focused_node) {
    return JsEvalResult{true, {}, false};
  }

  NodeId prev = focused_node;
  focused_node = target_id;
  if (emit_op) {
    ops.push_back(OpSetFocus{target_id});
  }

  JsEvalResult out{true, {}, false};

  auto invoke = [&](const std::unordered_map<NodeId, uint32_t>& map, NodeId nid) -> bool {
    auto it = map.find(nid);
    if (it == map.end()) return true;
    JSValueConst fn = get_retained(it->second);
    if (!JS_IsFunction(ctx, fn)) return true;
    JSValue fn_dup = JS_DupValue(ctx, fn);
    JSValue res = JS_UNDEFINED;
    graph.batch([&]() { res = JS_Call(ctx, fn_dup, JS_UNDEFINED, 0, nullptr); });
    JS_FreeValue(ctx, fn_dup);
    if (JS_IsException(res)) {
      std::string err = format_js_exception(ctx);
      if (report_errors) {
        report_error(err);
      } else {
        out.ok = false;
        out.error = std::move(err);
      }
      return false;
    }
    JS_FreeValue(ctx, res);
    return true;
  };

  if (prev != kInvalidNodeId) {
    if (!invoke(blur_handlers, prev) && !report_errors) {
      return out;
    }
  }
  if (target_id != kInvalidNodeId && focused_node == target_id) {
    if (!invoke(focus_handlers, target_id) && !report_errors) {
      return out;
    }
  }
  return out;
}

bool JsRuntime::Impl::is_overlay_modal(NodeId id) const noexcept {
  if (!has_node_tag(id) || get_node_tag(id) != Tag::Overlay) return false;
  auto it = overlay_props.find(id);
  return (it == overlay_props.end()) ? true : it->second.modal;
}

bool JsRuntime::Impl::is_attached_to_root(NodeId id) const noexcept {
  NodeId cur = id;
  for (int depth = 0; depth < 512 && cur != kInvalidNodeId; ++depth) {
    if (cur == kRootNodeId) return true;
    cur = get_node_parent(cur);
  }
  return false;
}

bool JsRuntime::Impl::is_descendant_of(NodeId id, NodeId ancestor) const noexcept {
  if (id == kInvalidNodeId || ancestor == kInvalidNodeId) return false;
  NodeId cur = id;
  for (int depth = 0; depth < 512 && cur != kInvalidNodeId; ++depth) {
    if (cur == ancestor) return true;
    if (cur == kRootNodeId) break;
    cur = get_node_parent(cur);
  }
  return false;
}

bool JsRuntime::Impl::is_tab_focusable(NodeId id) const noexcept {
  if (!has_node_tag(id)) return false;
  if (id < node_style_focusable.size() && node_style_focusable[id] != 0) {
    return true;
  }
  Tag t = get_node_tag(id);
  if (t == Tag::Input) {
    auto it = input_props.find(id);
    return (it == input_props.end()) ? true : it->second.editable;
  }
  if (t != Tag::Window && t != Tag::Overlay) {
    if (auto it = event_masks.find(id); it != event_masks.end()) {
      if (it->second.has(EventMask::kFocus) || it->second.has(EventMask::kBlur)) {
        return true;
      }
    }
  }
  return false;
}

void JsRuntime::Impl::collect_focusable_descendants(NodeId root_id, std::vector<NodeId>& out) const {
  if (root_id == kInvalidNodeId || root_id >= node_children.size()) return;
  for (NodeId child : node_children[root_id]) {
    if (!is_node_alive(child)) continue;
    if (is_tab_focusable(child)) {
      out.push_back(child);
    }
    collect_focusable_descendants(child, out);
  }
}

void JsRuntime::Impl::activate_modal_overlay(NodeId ov_id) {
  for (const auto& entry : modal_overlays) {
    if (entry.overlay_id == ov_id) return;
  }

  bool already_inside = (focused_node != kInvalidNodeId && is_descendant_of(focused_node, ov_id));
  NodeId saved = focused_node;
  if (already_inside) {
    if (auto it = overlay_pre_open_focus.find(ov_id); it != overlay_pre_open_focus.end()) {
      saved = it->second;
    } else {
      saved = kInvalidNodeId;
    }
  }
  overlay_pre_open_focus.erase(ov_id);

  if (already_inside) {
    modal_overlays.push_back(ModalOverlayEntry{ov_id, saved, false});
    return;
  }

  std::vector<NodeId> focusables;
  collect_focusable_descendants(ov_id, focusables);
  if (!focusables.empty()) {
    modal_overlays.push_back(ModalOverlayEntry{ov_id, saved, false});
    set_focus_internal(focusables.front(), /*emit_op=*/true, /*report_errors=*/true);
  } else {
    modal_overlays.push_back(ModalOverlayEntry{ov_id, saved, true});
    set_focus_internal(ov_id, /*emit_op=*/true, /*report_errors=*/true);
  }
}

void JsRuntime::Impl::deactivate_modal_overlay(NodeId ov_id) {
  auto it = std::find_if(modal_overlays.begin(),
                         modal_overlays.end(),
                         [ov_id](const ModalOverlayEntry& e) { return e.overlay_id == ov_id; });
  if (it == modal_overlays.end()) return;

  bool was_top = (it + 1 == modal_overlays.end());
  ModalOverlayEntry entry = *it;
  size_t idx = static_cast<size_t>(it - modal_overlays.begin());
  modal_overlays.erase(it);

  if (!was_top) {
    if (idx < modal_overlays.size() && modal_overlays[idx].saved_focus != kInvalidNodeId &&
        is_descendant_of(modal_overlays[idx].saved_focus, ov_id)) {
      modal_overlays[idx].saved_focus = entry.saved_focus;
    }
    return;
  }

  if (entry.saved_focus != kInvalidNodeId && has_node_tag(entry.saved_focus) &&
      is_attached_to_root(entry.saved_focus) && !is_descendant_of(entry.saved_focus, ov_id)) {
    set_focus_internal(entry.saved_focus, /*emit_op=*/true, /*report_errors=*/true);
  } else if (!modal_overlays.empty()) {
    NodeId lower_ov = modal_overlays.back().overlay_id;
    std::vector<NodeId> focusables;
    collect_focusable_descendants(lower_ov, focusables);
    NodeId fallback = !focusables.empty() ? focusables.front() : lower_ov;
    set_focus_internal(fallback, /*emit_op=*/true, /*report_errors=*/true);
  } else {
    set_focus_internal(kInvalidNodeId, /*emit_op=*/true, /*report_errors=*/true);
  }
}

void JsRuntime::Impl::on_subtree_attached(NodeId child) {
  if (!is_attached_to_root(child)) return;

  // Activate any modal overlays inside this newly attached subtree.
  std::vector<NodeId> stack;
  stack.push_back(child);
  while (!stack.empty()) {
    NodeId cur = stack.back();
    stack.pop_back();
    if (!is_node_alive(cur)) continue;
    if (is_overlay_modal(cur)) {
      activate_modal_overlay(cur);
    }
    if (cur < node_children.size()) {
      const auto& kids = node_children[cur];
      for (size_t i = kids.size(); i-- > 0;) {
        stack.push_back(kids[i]);
      }
    }
  }

  // If the top modal overlay only had provisional focus on itself, upgrade to first focusable child.
  if (!modal_overlays.empty() && modal_overlays.back().provisional_focus) {
    NodeId top_ov = modal_overlays.back().overlay_id;
    if (child != top_ov && is_descendant_of(child, top_ov)) {
      std::vector<NodeId> focusables;
      collect_focusable_descendants(top_ov, focusables);
      if (!focusables.empty()) {
        modal_overlays.back().provisional_focus = false;
        set_focus_internal(focusables.front(), /*emit_op=*/true, /*report_errors=*/true);
      }
    }
  }
}

void JsRuntime::Impl::on_subtree_detached(NodeId child) {
  if (modal_overlays.empty()) return;
  // Deactivate from top of stack down so nested modals unwind cleanly.
  std::vector<NodeId> to_deactivate;
  for (size_t i = modal_overlays.size(); i-- > 0;) {
    NodeId ov = modal_overlays[i].overlay_id;
    if (ov == child || is_descendant_of(ov, child)) {
      to_deactivate.push_back(ov);
    }
  }
  for (NodeId ov : to_deactivate) {
    deactivate_modal_overlay(ov);
  }
}

void JsRuntime::Impl::check_provisional_modal_focus(NodeId id) {
  if (modal_overlays.empty() || !modal_overlays.back().provisional_focus) return;
  NodeId top_ov = modal_overlays.back().overlay_id;
  if (id != top_ov && is_descendant_of(id, top_ov)) {
    modal_overlays.back().provisional_focus = false;
    set_focus_internal(id, /*emit_op=*/true, /*report_errors=*/true);
  }
}

JsEvalResult JsRuntime::Impl::advance_tab_focus(NodeId target, bool backward, bool report_errors) {
  NodeId scope_root = kInvalidNodeId;
  if (!modal_overlays.empty()) {
    scope_root = modal_overlays.back().overlay_id;
  } else {
    NodeId cur = target;
    for (int depth = 0; depth < 512 && cur != kInvalidNodeId; ++depth) {
      if (has_node_tag(cur) && get_node_tag(cur) == Tag::Window) {
        scope_root = cur;
        break;
      }
      if (cur == kRootNodeId) break;
      cur = get_node_parent(cur);
    }
    if (scope_root == kInvalidNodeId) {
      scope_root = (primary_window_id != kInvalidNodeId && has_node_tag(primary_window_id))
                       ? primary_window_id
                       : kRootNodeId;
    }
  }

  std::vector<NodeId> focusables;
  collect_focusable_descendants(scope_root, focusables);
  if (focusables.empty()) {
    if (!modal_overlays.empty()) {
      return set_focus_internal(scope_root, /*emit_op=*/true, report_errors);
    }
    return JsEvalResult{true, {}, false};
  }

  size_t next_idx = 0;
  auto it = std::find(focusables.begin(), focusables.end(), focused_node);
  if (it != focusables.end()) {
    size_t idx = static_cast<size_t>(it - focusables.begin());
    if (backward) {
      next_idx = (idx == 0) ? (focusables.size() - 1) : (idx - 1);
    } else {
      next_idx = (idx + 1) % focusables.size();
    }
  } else {
    next_idx = backward ? (focusables.size() - 1) : 0;
  }

  return set_focus_internal(focusables[next_idx], /*emit_op=*/true, report_errors);
}

JSValue JsRuntime::Impl::js_node_set_pointer_capture(JSContext* ctx,
                                                     JSValueConst this_val,
                                                     int argc,
                                                     JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  NodeId id = self ? self->unwrap_node(this_val) : kInvalidNodeId;
  if (id == kInvalidNodeId) return JS_UNDEFINED;
  int32_t pointer_id = 1;
  if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
    JS_ToInt32(ctx, &pointer_id, argv[0]);
  }
  self->set_pointer_capture(id, pointer_id);
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_node_release_pointer_capture(JSContext* ctx,
                                                         JSValueConst this_val,
                                                         int argc,
                                                         JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  NodeId id = self ? self->unwrap_node(this_val) : kInvalidNodeId;
  if (id == kInvalidNodeId) return JS_UNDEFINED;
  int32_t pointer_id = 1;
  if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
    JS_ToInt32(ctx, &pointer_id, argv[0]);
  }
  self->release_pointer_capture(id, pointer_id);
  return JS_UNDEFINED;
}

JSValue JsRuntime::Impl::js_node_has_pointer_capture(JSContext* ctx,
                                                     JSValueConst this_val,
                                                     int argc,
                                                     JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  NodeId id = self ? self->unwrap_node(this_val) : kInvalidNodeId;
  if (id == kInvalidNodeId) return JS_FALSE;
  int32_t pointer_id = 1;
  if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
    JS_ToInt32(ctx, &pointer_id, argv[0]);
  }
  return JS_NewBool(ctx, self->has_pointer_capture(id, pointer_id) ? 1 : 0);
}

JSValue JsRuntime::Impl::make_pointer_event_js(NodeId target_id, const PointerEvent& event) {
  JSValue ev = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(ctx, ev, "x", JS_NewFloat64(ctx, event.x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "y", JS_NewFloat64(ctx, event.y), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "clientX", JS_NewFloat64(ctx, event.client_x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "clientY", JS_NewFloat64(ctx, event.client_y), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "button", JS_NewInt32(ctx, event.button), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "buttons", JS_NewUint32(ctx, event.buttons), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "pointerId", JS_NewInt32(ctx, event.pointer_id), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "ctrl", JS_NewBool(ctx, event.ctrl ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "shift", JS_NewBool(ctx, event.shift ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "alt", JS_NewBool(ctx, event.alt ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "meta", JS_NewBool(ctx, event.meta ? 1 : 0), JS_PROP_C_W_E);

  JSValue data[2] = {JS_NewUint32(ctx, target_id), JS_NewInt32(ctx, event.pointer_id)};
  JSValue set_fn = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        auto* self = from_ctx(c);
        uint32_t nid = 0;
        int32_t pid = 1;
        JS_ToUint32(c, &nid, d[0]);
        JS_ToInt32(c, &pid, d[1]);
        if (self) self->set_pointer_capture(static_cast<NodeId>(nid), pid);
        return JS_UNDEFINED;
      },
      0,
      0,
      2,
      data);
  JSValue rel_fn = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        auto* self = from_ctx(c);
        uint32_t nid = 0;
        int32_t pid = 1;
        JS_ToUint32(c, &nid, d[0]);
        JS_ToInt32(c, &pid, d[1]);
        if (self) self->release_pointer_capture(static_cast<NodeId>(nid), pid);
        return JS_UNDEFINED;
      },
      0,
      0,
      2,
      data);
  JSValue has_fn = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        auto* self = from_ctx(c);
        uint32_t nid = 0;
        int32_t pid = 1;
        JS_ToUint32(c, &nid, d[0]);
        JS_ToInt32(c, &pid, d[1]);
        return JS_NewBool(c, (self && self->has_pointer_capture(static_cast<NodeId>(nid), pid)) ? 1 : 0);
      },
      0,
      0,
      2,
      data);
  JS_FreeValue(ctx, data[0]);
  JS_FreeValue(ctx, data[1]);

  JS_DefinePropertyValueStr(ctx, ev, "setPointerCapture", set_fn, JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "releasePointerCapture", rel_fn, JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "hasPointerCapture", has_fn, JS_PROP_C_W_E);
  return ev;
}

// ---- Built-in ES Module initializers ----
int JsRuntime::Impl::init_mod_cppsh(JSContext* ctx, JSModuleDef* m) {
  auto* self = from_ctx(ctx);
  JS_SetModuleExport(ctx, m, "signal", JS_NewCFunction(ctx, &Impl::js_signal, "signal", 1));
  JS_SetModuleExport(ctx, m, "computed", JS_NewCFunction(ctx, &Impl::js_computed, "computed", 1));
  JS_SetModuleExport(ctx, m, "effect", JS_NewCFunction(ctx, &Impl::js_effect, "effect", 1));
  JS_SetModuleExport(ctx, m, "batch", JS_NewCFunction(ctx, &Impl::js_batch, "batch", 1));
  JS_SetModuleExport(
      ctx, m, "untracked", JS_NewCFunction(ctx, &Impl::js_untracked, "untracked", 1));
  JS_SetModuleExport(ctx, m, "cleanup", JS_NewCFunction(ctx, &Impl::js_cleanup, "cleanup", 1));
  JS_SetModuleExport(ctx, m, "mount", JS_NewCFunction(ctx, &Impl::js_mount, "mount", 1));
  JS_SetModuleExport(
      ctx, m, "context", JS_NewCFunction(ctx, &Impl::js_create_context, "context", 1));
  JS_SetModuleExport(
      ctx, m, "createContext", JS_NewCFunction(ctx, &Impl::js_create_context, "createContext", 1));
  JS_SetModuleExport(ctx,
                     m,
                     "ErrorBoundary",
                     JS_NewCFunction(ctx, &Impl::js_error_boundary, "ErrorBoundary", 1));

  // Reactive environment signals
  JS_SetModuleExport(ctx, m, "windowSize", self->make_readonly_signal_js(self->env_window_size_sig));
  JS_SetModuleExport(ctx, m, "colorScheme", self->make_readonly_signal_js(self->env_color_scheme_sig));
  JS_SetModuleExport(ctx, m, "scaleFactor", self->make_readonly_signal_js(self->env_scale_factor_sig));

  auto export_host = [&](const char* name, Tag tag) {
    JS_SetModuleExport(ctx,
                       m,
                       name,
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_host_component,
                                            name,
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(tag)));
  };
  export_host("View", Tag::View);
  export_host("Text", Tag::Text);
  export_host("Span", Tag::Text);
  export_host("Scroll", Tag::Scroll);
  export_host("Input", Tag::Input);
  export_host("Image", Tag::Image);
  export_host("Icon", Tag::Icon);
  export_host("Overlay", Tag::Overlay);
  export_host("Native", Tag::Native);

  JS_SetModuleExport(ctx, m, "If", JS_NewCFunction(ctx, &Impl::js_if_component, "If", 1));
  JS_SetModuleExport(ctx, m, "Each", JS_NewCFunction(ctx, &Impl::js_each_component, "Each", 1));
  JS_SetModuleExport(ctx, m, "List", JS_NewCFunction(ctx, &Impl::js_list_component, "List", 1));

  JSValue animated = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(
      ctx, animated, "value", JS_NewCFunction(ctx, &Impl::js_animated_value, "value", 1), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, animated, "timing", JS_NewCFunction(ctx, &Impl::js_animated_timing, "timing", 2), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, animated, "spring", JS_NewCFunction(ctx, &Impl::js_animated_spring, "spring", 2), JS_PROP_C_W_E);
  JS_SetModuleExport(ctx, m, "Animated", animated);

  JSValue clipboard = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(
      ctx,
      clipboard,
      "writeText",
      JS_NewCFunction(ctx, &Impl::js_clipboard_write, "writeText", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      clipboard,
      "readText",
      JS_NewCFunction(ctx, &Impl::js_clipboard_read, "readText", 0),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      clipboard,
      "writeImage",
      JS_NewCFunction(ctx, &Impl::js_clipboard_write_image, "writeImage", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      clipboard,
      "readImage",
      JS_NewCFunction(ctx, &Impl::js_clipboard_read_image, "readImage", 0),
      JS_PROP_C_W_E);
  JS_SetModuleExport(ctx, m, "Clipboard", clipboard);

  JSValue storage = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(
      ctx, storage, "get", JS_NewCFunction(ctx, &Impl::js_storage_get, "get", 1), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, storage, "set", JS_NewCFunction(ctx, &Impl::js_storage_set, "set", 2), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, storage, "remove", JS_NewCFunction(ctx, &Impl::js_storage_remove, "remove", 1), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, storage, "clear", JS_NewCFunction(ctx, &Impl::js_storage_clear, "clear", 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, storage, "keys", JS_NewCFunction(ctx, &Impl::js_storage_keys, "keys", 0), JS_PROP_C_W_E);
  JS_SetModuleExport(ctx, m, "Storage", storage);
  return 0;
}

int JsRuntime::Impl::init_mod_rt(JSContext* ctx, JSModuleDef* m) {
  JS_SetModuleExport(ctx, m, "element", JS_NewCFunction(ctx, &Impl::js_rt_element, "element", 1));
  JS_SetModuleExport(ctx, m, "text", JS_NewCFunction(ctx, &Impl::js_rt_text, "text", 1));
  JS_SetModuleExport(ctx, m, "append", JS_NewCFunction(ctx, &Impl::js_rt_append, "append", 2));
  JS_SetModuleExport(ctx, m, "insert", JS_NewCFunction(ctx, &Impl::js_rt_insert, "insert", 2));
  JS_SetModuleExport(ctx, m, "prop", JS_NewCFunction(ctx, &Impl::js_rt_prop, "prop", 3));
  JS_SetModuleExport(
      ctx, m, "bindProp", JS_NewCFunction(ctx, &Impl::js_rt_bind_prop, "bindProp", 3));
  JS_SetModuleExport(
      ctx, m, "component", JS_NewCFunction(ctx, &Impl::js_rt_component, "component", 2));
  JS_SetModuleExport(ctx, m, "cond", JS_NewCFunction(ctx, &Impl::js_rt_cond, "cond", 3));
  JS_SetModuleExport(ctx, m, "each", JS_NewCFunction(ctx, &Impl::js_rt_each, "each", 3));
  JS_SetModuleExport(
      ctx, m, "template", JS_NewCFunction(ctx, &Impl::js_rt_template, "template", 1));
  JS_SetModuleExport(ctx, m, "clone", JS_NewCFunction(ctx, &Impl::js_rt_clone, "clone", 1));
  JS_SetModuleExport(ctx, m, "spread", JS_NewCFunction(ctx, &Impl::js_rt_spread, "spread", 2));
  JS_SetModuleExport(ctx, m, "merge", JS_NewCFunction(ctx, &Impl::js_rt_merge, "merge", 2));
  return 0;
}

JSModuleDef* JsRuntime::Impl::module_loader(JSContext* ctx, const char* module_name, void* /*opaque*/) {
  auto* self = from_ctx(ctx);
  std::string_view name(module_name);
  if (name == "cppsh" || name == "nsh") {
    JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_cppsh);
    if (!m) return nullptr;
    for (const char* exp : {"signal",
                            "computed",
                            "effect",
                            "batch",
                            "untracked",
                            "cleanup",
                            "mount",
                            "context",
                            "createContext",
                            "ErrorBoundary",
                            "windowSize",
                            "colorScheme",
                            "scaleFactor",
                            "View",
                            "Text",
                            "Span",
                            "Scroll",
                            "Input",
                            "Image",
                            "Icon",
                            "Overlay",
                            "Native",
                            "List",
                            "Animated",
                            "Clipboard",
                            "Storage",
                            "If",
                            "Each"}) {
      JS_AddModuleExport(ctx, m, exp);
    }
    return m;
  }
  if (name == "cppsh:rt" || name == "nsh:rt") {
    JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_rt);
    if (!m) return nullptr;
    for (const char* exp : {"element",
                            "text",
                            "append",
                            "insert",
                            "prop",
                            "bindProp",
                            "component",
                            "cond",
                            "each",
                            "template",
                            "clone",
                            "spread",
                            "merge"}) {
      JS_AddModuleExport(ctx, m, exp);
    }
    return m;
  }
  if (name == "cppsh/desktop" || name == "nsh/desktop") {
    JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_desktop);
    if (!m) return nullptr;
    for (const char* exp : {"Window",
                            "openFileDialog",
                            "openFolderDialog",
                            "saveFileDialog",
                            "openExternal",
                            "notify",
                            "maximizeWindow",
                            "unmaximizeWindow",
                            "minimizeWindow",
                            "fullscreenWindow",
                            "unfullscreenWindow",
                            "requestAttention",
                            "windowAction"}) {
      JS_AddModuleExport(ctx, m, exp);
    }
    return m;
  }

  if (self && self->registry) {
    if (const NativeModuleSpec* spec = self->registry->find_module(name)) {
      JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_registry);
      if (!m) return nullptr;
      self->module_specs[m] = spec;
      for (const auto& [fn_name, _] : spec->sync_fns) {
        JS_AddModuleExport(ctx, m, fn_name.c_str());
      }
      for (const auto& [fn_name, _] : spec->async_fns) {
        JS_AddModuleExport(ctx, m, fn_name.c_str());
      }
      return m;
    }
  }

  JS_ThrowReferenceError(ctx, "unknown native module '%s'", module_name);
  return nullptr;
}

JsRuntime::Impl::Impl(std::shared_ptr<const NativeRegistry> reg, JsHostServices svc)
    : registry(std::move(reg)), services(std::move(svc)) {
  rt = JS_NewRuntime();
  JS_SetRuntimeOpaque(rt, this);
  JS_SetModuleLoaderFunc(rt, nullptr, &Impl::module_loader, this);

  ctx = JS_NewContext(rt);
  JS_SetContextOpaque(ctx, this);
  atoms.init(ctx);

  JS_NewClassID(rt, &node_class_id);
  JSClassDef node_def{};
  node_def.class_name = "CppshNode";
  node_def.finalizer = &Impl::node_finalizer;
  JS_NewClass(rt, node_class_id, &node_def);
  JSValue node_proto = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(
      ctx, node_proto, "focus", JS_NewCFunction(ctx, &Impl::js_node_focus, "focus", 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, node_proto, "blur", JS_NewCFunction(ctx, &Impl::js_node_blur, "blur", 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      node_proto,
      "setPointerCapture",
      JS_NewCFunction(ctx, &Impl::js_node_set_pointer_capture, "setPointerCapture", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      node_proto,
      "releasePointerCapture",
      JS_NewCFunction(ctx, &Impl::js_node_release_pointer_capture, "releasePointerCapture", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      node_proto,
      "hasPointerCapture",
      JS_NewCFunction(ctx, &Impl::js_node_has_pointer_capture, "hasPointerCapture", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      node_proto,
      "getCaretRect",
      JS_NewCFunction(ctx, &Impl::js_node_get_caret_rect, "getCaretRect", 0),
      JS_PROP_C_W_E);
  JS_SetClassProto(ctx, node_class_id, node_proto);

  JS_NewClassID(rt, &gc_root_class_id);
  JSClassDef gc_def{};
  gc_def.class_name = "CppshGcRoot";
  gc_def.gc_mark = &Impl::gc_root_mark;
  JS_NewClass(rt, gc_root_class_id, &gc_def);

  JSValue global = JS_GetGlobalObject(ctx);
  gc_root = JS_NewObjectClass(ctx, static_cast<int>(gc_root_class_id));
  JS_DefinePropertyValueStr(ctx, global, kGcRootProp, JS_DupValue(ctx, gc_root), 0);

  // Initialize env signals
  env_window_size_sig = graph.create_signal();
  env_color_scheme_sig = graph.create_signal();
  env_scale_factor_sig = graph.create_signal();
  sync_env_signals(current_env);

  // Globals
  JS_DefinePropertyValueStr(
      ctx, global, "If", JS_NewCFunction(ctx, &Impl::js_if_component, "If", 1), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, global, "Each", JS_NewCFunction(ctx, &Impl::js_each_component, "Each", 1), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      global,
      "setTimeout",
      JS_NewCFunctionMagic(ctx, &Impl::js_set_timer, "setTimeout", 2, JS_CFUNC_generic_magic, 0),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      global,
      "setInterval",
      JS_NewCFunctionMagic(ctx, &Impl::js_set_timer, "setInterval", 2, JS_CFUNC_generic_magic, 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      global,
      "clearTimeout",
      JS_NewCFunction(ctx, &Impl::js_clear_timer, "clearTimeout", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      global,
      "clearInterval",
      JS_NewCFunction(ctx, &Impl::js_clear_timer, "clearInterval", 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx, global, "fetch", JS_NewCFunction(ctx, &Impl::js_fetch, "fetch", 2), JS_PROP_C_W_E);

  JSValue console_obj = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(
      ctx,
      console_obj,
      "log",
      JS_NewCFunctionMagic(ctx, &Impl::js_console_log, "log", 1, JS_CFUNC_generic_magic, 0),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      console_obj,
      "warn",
      JS_NewCFunctionMagic(ctx, &Impl::js_console_log, "warn", 1, JS_CFUNC_generic_magic, 1),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      ctx,
      console_obj,
      "error",
      JS_NewCFunctionMagic(ctx, &Impl::js_console_log, "error", 1, JS_CFUNC_generic_magic, 2),
      JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, global, "console", console_obj, JS_PROP_C_W_E);

  init_web_globals(global);
  init_websocket_global(global);

  JS_FreeValue(ctx, global);
}

JsRuntime::Impl::~Impl() {
  modal_overlays.clear();
  overlay_pre_open_focus.clear();
  focused_node = kInvalidNodeId;
  if (mount_owner.has_value()) {
    graph.dispose_owner(*mount_owner);
    mount_owner.reset();
  }
  each_states.clear();
  cond_states.clear();
  list_states.clear();
  error_boundaries.clear();
  templates.clear();
  context_defaults.clear();
  timers.clear();
  pending_promises.clear();
  cleanup_websockets();

  for (auto& v : signal_values) {
    JS_FreeValue(ctx, v);
    v = JS_UNDEFINED;
  }
  signal_values.clear();

  for (auto& v : retained) {
    JS_FreeValue(ctx, v);
    v = JS_UNDEFINED;
  }
  retained.clear();
  free_retained.clear();
  press_handlers.clear();
  change_text_handlers.clear();
  submit_handlers.clear();
  scroll_handlers.clear();
  dismiss_handlers.clear();
  close_handlers.clear();
  native_event_handlers.clear();
  key_down_handlers.clear();
  key_up_handlers.clear();
  hover_in_handlers.clear();
  hover_out_handlers.clear();
  focus_handlers.clear();
  blur_handlers.clear();
  pointer_down_handlers.clear();
  pointer_move_handlers.clear();
  pointer_up_handlers.clear();
  context_menu_handlers.clear();
  file_drop_handlers.clear();
  pointer_captures.clear();

  JSValue global = JS_GetGlobalObject(ctx);
  JSAtom root_atom = JS_NewAtom(ctx, kGcRootProp);
  JS_DeleteProperty(ctx, global, root_atom, 0);
  JS_FreeAtom(ctx, root_atom);
  JS_FreeValue(ctx, global);
  JS_FreeValue(ctx, gc_root);
  gc_root = JS_UNDEFINED;

  atoms.destroy(ctx);
  JS_SetRuntimeOpaque(rt, nullptr);
  JS_FreeContext(ctx);
  JS_FreeRuntime(rt);
}

JsRuntime::JsRuntime(std::shared_ptr<const NativeRegistry> registry, JsHostServices services)
    : impl_(std::make_unique<Impl>(std::move(registry), std::move(services))) {}

JsRuntime::~JsRuntime() = default;

void JsRuntime::set_base_dir(std::string dir) {
  impl_->base_dir = std::move(dir);
}

void JsRuntime::set_env(const EnvState& env) {
  impl_->sync_env_signals(env);
}

BytecodeResult JsRuntime::compile_bytecode(std::string_view source,
                                           std::string_view filename,
                                           std::shared_ptr<const NativeRegistry> registry) {
  BytecodeResult out;
  JsRuntime temp_rt(std::move(registry));
  std::string fname(filename);
  JSValue val = JS_Eval(temp_rt.impl_->ctx,
                        source.data(),
                        source.size(),
                        fname.c_str(),
                        JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(val)) {
    out.ok = false;
    out.error = format_js_exception(temp_rt.impl_->ctx);
    return out;
  }

  size_t bc_len = 0;
  uint8_t* bc_buf = JS_WriteObject(temp_rt.impl_->ctx, &bc_len, val, JS_WRITE_OBJ_BYTECODE);
  JS_FreeValue(temp_rt.impl_->ctx, val);
  if (!bc_buf || bc_len == 0) {
    out.ok = false;
    out.error = "JS_WriteObject failed";
    return out;
  }

  out.bytes.resize(4 + bc_len);
  std::memcpy(out.bytes.data(), kBytecodeMagic, 4);
  std::memcpy(out.bytes.data() + 4, bc_buf, bc_len);
  js_free(temp_rt.impl_->ctx, bc_buf);
  return out;
}

JsEvalResult JsRuntime::eval_bytecode(std::span<const uint8_t> bytes) {
  if (bytes.size() < 4 || std::memcmp(bytes.data(), kBytecodeMagic, 4) != 0) {
    return JsEvalResult{false, "invalid QJSB bytecode header"};
  }
  JSValue obj = JS_ReadObject(
      impl_->ctx, bytes.data() + 4, bytes.size() - 4, JS_READ_OBJ_BYTECODE);
  if (JS_IsException(obj)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }
  if (JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE) {
    if (JS_ResolveModule(impl_->ctx, obj) < 0) {
      JS_FreeValue(impl_->ctx, obj);
      return JsEvalResult{false, format_js_exception(impl_->ctx)};
    }
  }
  JSValue eval_res = JS_EvalFunction(impl_->ctx, obj);
  if (JS_IsException(eval_res)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }
  if (JS_IsPromise(eval_res)) {
    auto drain = drain_jobs();
    JSPromiseStateEnum state = JS_PromiseState(impl_->ctx, eval_res);
    if (state == JS_PROMISE_REJECTED) {
      JSValue reason = JS_PromiseResult(impl_->ctx, eval_res);
      std::string err = js_to_std_string(impl_->ctx, reason);
      JS_FreeValue(impl_->ctx, reason);
      JS_FreeValue(impl_->ctx, eval_res);
      return JsEvalResult{false, err};
    }
    JS_FreeValue(impl_->ctx, eval_res);
    return drain;
  }
  JS_FreeValue(impl_->ctx, eval_res);
  return drain_jobs();
}

JsEvalResult JsRuntime::eval_module(std::string_view source, std::string_view filename) {
  std::string fname(filename);
  if (impl_->base_dir.empty()) {
    std::filesystem::path p(fname);
    if (p.has_parent_path()) {
      impl_->base_dir = p.parent_path().string();
    }
  }
  if (source.size() >= 4 && std::memcmp(source.data(), kBytecodeMagic, 4) == 0) {
    return eval_bytecode(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(source.data()), source.size()));
  }

  JSValue val = JS_Eval(impl_->ctx,
                        source.data(),
                        source.size(),
                        fname.c_str(),
                        JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(val)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }

  JSValue eval_res = JS_EvalFunction(impl_->ctx, val);
  if (JS_IsException(eval_res)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }

  if (JS_IsPromise(eval_res)) {
    auto drain = drain_jobs();
    JSPromiseStateEnum state = JS_PromiseState(impl_->ctx, eval_res);
    if (state == JS_PROMISE_REJECTED) {
      JSValue reason = JS_PromiseResult(impl_->ctx, eval_res);
      std::string err = js_to_std_string(impl_->ctx, reason);
      JS_FreeValue(impl_->ctx, reason);
      JS_FreeValue(impl_->ctx, eval_res);
      return JsEvalResult{false, err};
    }
    JS_FreeValue(impl_->ctx, eval_res);
    return drain;
  }

  JS_FreeValue(impl_->ctx, eval_res);
  return drain_jobs();
}

namespace {

JsEvalResult dispatch_zero_arg_handler(JSContext* ctx,
                                       ReactiveGraph& graph,
                                       const std::unordered_map<NodeId, uint32_t>& map,
                                       const std::vector<JSValue>& retained,
                                       NodeId node_id,
                                       std::function<JsEvalResult()> drain_fn) {
  auto it = map.find(node_id);
  if (it == map.end()) return JsEvalResult{true, {}};
  uint32_t h = it->second;
  if (h == 0 || h > retained.size()) return JsEvalResult{true, {}};
  JSValueConst fn = retained[h - 1];
  if (!JS_IsFunction(ctx, fn)) return JsEvalResult{true, {}};

  JSValue res = JS_UNDEFINED;
  graph.batch([&]() { res = JS_Call(ctx, fn, JS_UNDEFINED, 0, nullptr); });
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(ctx)};
  JS_FreeValue(ctx, res);
  return drain_fn();
}

}  // namespace

JsEvalResult JsRuntime::dispatch_press(NodeId node_id) {
  return dispatch_zero_arg_handler(
      impl_->ctx, impl_->graph, impl_->press_handlers, impl_->retained, node_id,
      [this]() { return drain_jobs(); });
}

JsEvalResult JsRuntime::dispatch_hover_in(NodeId node_id) {
  return dispatch_zero_arg_handler(
      impl_->ctx, impl_->graph, impl_->hover_in_handlers, impl_->retained, node_id,
      [this]() { return drain_jobs(); });
}

JsEvalResult JsRuntime::dispatch_hover_out(NodeId node_id) {
  return dispatch_zero_arg_handler(
      impl_->ctx, impl_->graph, impl_->hover_out_handlers, impl_->retained, node_id,
      [this]() { return drain_jobs(); });
}

JsEvalResult JsRuntime::dispatch_focus(NodeId node_id) {
  if (!impl_->modal_overlays.empty() && node_id != kInvalidNodeId) {
    NodeId top_ov = impl_->modal_overlays.back().overlay_id;
    if (!impl_->is_descendant_of(node_id, top_ov)) {
      // Trap focus inside active modal overlay.
      NodeId keep = (impl_->focused_node != kInvalidNodeId &&
                     impl_->is_descendant_of(impl_->focused_node, top_ov))
                        ? impl_->focused_node
                        : kInvalidNodeId;
      if (keep == kInvalidNodeId) {
        std::vector<NodeId> focusables;
        impl_->collect_focusable_descendants(top_ov, focusables);
        keep = !focusables.empty() ? focusables.front() : top_ov;
      }
      if (keep == impl_->focused_node) {
        impl_->ops.push_back(OpSetFocus{keep});
        return drain_jobs();
      }
      auto res = impl_->set_focus_internal(keep, /*emit_op=*/true, /*report_errors=*/false);
      if (!res.ok) return res;
      return drain_jobs();
    }
  }
  auto res = impl_->set_focus_internal(node_id, /*emit_op=*/false, /*report_errors=*/false);
  if (!res.ok) return res;
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_blur(NodeId node_id) {
  if (impl_->focused_node != node_id) {
    return JsEvalResult{true, {}, false};
  }
  auto res = impl_->set_focus_internal(kInvalidNodeId, /*emit_op=*/false, /*report_errors=*/false);
  if (!res.ok) return res;
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_change_text(NodeId node_id, std::string_view text) {
  auto it = impl_->change_text_handlers.find(node_id);
  if (it == impl_->change_text_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue arg = JS_NewStringLen(impl_->ctx, text.data(), text.size());
  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &arg); });
  JS_FreeValue(impl_->ctx, arg);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_submit(NodeId node_id, std::string_view text) {
  auto it = impl_->submit_handlers.find(node_id);
  if (it == impl_->submit_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue arg = JS_NewStringLen(impl_->ctx, text.data(), text.size());
  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &arg); });
  JS_FreeValue(impl_->ctx, arg);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_scroll(NodeId node_id, ScrollMetrics metrics) {
  impl_->graph.batch([&]() {
    for (auto& [_, ls] : impl_->list_states) {
      if (!ls->disposed && ls->scroll_id == node_id) {
        if (ls->is_variable_height) {
          impl_->handle_variable_list_scroll(ls.get(), metrics);
        }
        JSValue sy = JS_NewFloat64(impl_->ctx, metrics.y);
        if (!js_strict_equal(impl_->ctx, impl_->get_signal_val(ls->scroll_y_sig), sy)) {
          impl_->set_signal_val(ls->scroll_y_sig, sy);
          impl_->graph.notify_signal(ls->scroll_y_sig);
        }
        JS_FreeValue(impl_->ctx, sy);

        if (metrics.viewport_height > 0.0f) {
          JSValue vh = JS_NewFloat64(impl_->ctx, metrics.viewport_height);
          if (!js_strict_equal(impl_->ctx, impl_->get_signal_val(ls->viewport_h_sig), vh)) {
            impl_->set_signal_val(ls->viewport_h_sig, vh);
            impl_->graph.notify_signal(ls->viewport_h_sig);
          }
          JS_FreeValue(impl_->ctx, vh);
        }
      }
    }
  });

  auto it = impl_->scroll_handlers.find(node_id);
  if (it == impl_->scroll_handlers.end()) return drain_jobs();
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return drain_jobs();

  JSValue ev = JS_NewObject(impl_->ctx);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "x", JS_NewFloat64(impl_->ctx, metrics.x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "y", JS_NewFloat64(impl_->ctx, metrics.y), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(impl_->ctx,
                            ev,
                            "viewportWidth",
                            JS_NewFloat64(impl_->ctx, metrics.viewport_width),
                            JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(impl_->ctx,
                            ev,
                            "viewportHeight",
                            JS_NewFloat64(impl_->ctx, metrics.viewport_height),
                            JS_PROP_C_W_E);

  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &ev); });
  JS_FreeValue(impl_->ctx, ev);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_dismiss(NodeId node_id) {
  return dispatch_zero_arg_handler(
      impl_->ctx, impl_->graph, impl_->dismiss_handlers, impl_->retained, node_id,
      [this]() { return drain_jobs(); });
}

JsEvalResult JsRuntime::dispatch_close(NodeId node_id) {
  return dispatch_zero_arg_handler(
      impl_->ctx, impl_->graph, impl_->close_handlers, impl_->retained, node_id,
      [this]() { return drain_jobs(); });
}

JsEvalResult JsRuntime::dispatch_native_event(NodeId node_id, const NativeValue& payload) {
  auto it = impl_->native_event_handlers.find(node_id);
  if (it == impl_->native_event_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue arg = detail::native_value_to_js(impl_->ctx, payload);
  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &arg); });
  JS_FreeValue(impl_->ctx, arg);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

namespace {

bool is_printable_single_codepoint(std::string_view key) noexcept {
  if (key.empty()) return false;
  auto b0 = static_cast<unsigned char>(key[0]);
  if (b0 < 0x80) {
    return key.size() == 1 && b0 >= 0x20 && b0 != 0x7F;
  }
  size_t expected = 0;
  if ((b0 & 0xE0) == 0xC0) expected = 2;
  else if ((b0 & 0xF0) == 0xE0) expected = 3;
  else if ((b0 & 0xF8) == 0xF0) expected = 4;
  else return false;
  if (key.size() != expected) return false;
  for (size_t i = 1; i < expected; ++i) {
    if ((static_cast<unsigned char>(key[i]) & 0xC0) != 0x80) return false;
  }
  return true;
}

void pop_last_utf8_codepoint(std::string& s) noexcept {
  while (!s.empty()) {
    auto b = static_cast<unsigned char>(s.back());
    s.pop_back();
    if ((b & 0xC0) != 0x80) break;
  }
}

}  // namespace

JsEvalResult JsRuntime::Impl::dispatch_key_event(NodeId node_id,
                                                 const KeyEvent& key_event,
                                                 bool is_down,
                                                 bool apply_input_default,
                                                 std::function<JsEvalResult()> drain_fn) {
  NodeId target = node_id;
  if (target == kInvalidNodeId) {
    if (focused_node != kInvalidNodeId && has_node_tag(focused_node)) {
      target = focused_node;
    } else if (!modal_overlays.empty() && has_node_tag(modal_overlays.back().overlay_id)) {
      target = modal_overlays.back().overlay_id;
    } else if (primary_window_id != kInvalidNodeId && has_node_tag(primary_window_id)) {
      target = primary_window_id;
    } else {
      target = kRootNodeId;
    }
  }

  // Snapshot ancestor chain from target up to root (covering enclosing <Window>).
  std::vector<NodeId> path;
  {
    NodeId cur = target;
    while (cur != kInvalidNodeId && path.size() < 512) {
      path.push_back(cur);
      if (cur == kRootNodeId) break;
      cur = get_node_parent(cur);
    }
  }

  auto& handler_map = is_down ? key_down_handlers : key_up_handlers;

  // State array [propagationStopped, defaultPrevented] avoids JS reference cycles & UAF.
  JSValue state_arr = JS_NewArray(ctx);
  JS_SetPropertyUint32(ctx, state_arr, 0, JS_FALSE);
  JS_SetPropertyUint32(ctx, state_arr, 1, JS_FALSE);

  JSValue target_js = wrap_node(target);
  JSValue ev = JS_NewObject(ctx);
  JS_DefinePropertyValueStr(
      ctx, ev, "key", JS_NewStringLen(ctx, key_event.key.data(), key_event.key.size()), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "ctrl", JS_NewBool(ctx, key_event.ctrl ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "shift", JS_NewBool(ctx, key_event.shift ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "alt", JS_NewBool(ctx, key_event.alt ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "meta", JS_NewBool(ctx, key_event.meta ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "repeat", JS_NewBool(ctx, key_event.repeat ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "target", JS_DupValue(ctx, target_js), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "currentTarget", JS_DupValue(ctx, target_js), JS_PROP_C_W_E);

  JSValue stop_fn = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        JS_SetPropertyUint32(c, d[0], 0, JS_TRUE);
        return JS_UNDEFINED;
      },
      0,
      0,
      1,
      &state_arr);
  JSValue prevent_fn = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        JS_SetPropertyUint32(c, d[0], 1, JS_TRUE);
        return JS_UNDEFINED;
      },
      0,
      0,
      1,
      &state_arr);
  JSValue dp_getter = JS_NewCFunctionData(
      ctx,
      [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
        return JS_GetPropertyUint32(c, d[0], 1);
      },
      0,
      0,
      1,
      &state_arr);

  JS_DefinePropertyValueStr(ctx, ev, "stopPropagation", stop_fn, JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, ev, "preventDefault", prevent_fn, JS_PROP_C_W_E);
  JSAtom dp_atom = JS_NewAtom(ctx, "defaultPrevented");
  JS_DefinePropertyGetSet(
      ctx, ev, dp_atom, dp_getter, JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
  JS_FreeAtom(ctx, dp_atom);

  JSAtom cur_target_atom = JS_NewAtom(ctx, "currentTarget");
  JsEvalResult out{true, {}, false};

  for (NodeId cur : path) {
    auto it = handler_map.find(cur);
    if (it == handler_map.end()) continue;
    uint32_t h = it->second;
    JSValueConst fn = get_retained(h);
    if (!JS_IsFunction(ctx, fn)) continue;

    JSValue fn_dup = JS_DupValue(ctx, fn);
    JSValue cur_js = (cur == target) ? JS_DupValue(ctx, target_js) : wrap_node(cur);
    JS_SetProperty(ctx, ev, cur_target_atom, cur_js);

    JSValue res = JS_UNDEFINED;
    graph.batch([&]() { res = JS_Call(ctx, fn_dup, JS_UNDEFINED, 1, &ev); });
    JS_FreeValue(ctx, fn_dup);

    if (JS_IsException(res)) {
      out.ok = false;
      out.error = format_js_exception(ctx);
      break;
    }
    JS_FreeValue(ctx, res);

    JSValue stopped_v = JS_GetPropertyUint32(ctx, state_arr, 0);
    bool stopped = JS_ToBool(ctx, stopped_v) > 0;
    JS_FreeValue(ctx, stopped_v);
    if (stopped) break;
  }

  JSValue dp_v = JS_GetPropertyUint32(ctx, state_arr, 1);
  bool default_prevented = JS_ToBool(ctx, dp_v) > 0;
  JS_FreeValue(ctx, dp_v);
  out.default_prevented = default_prevented;

  JS_FreeAtom(ctx, cur_target_atom);
  JS_FreeValue(ctx, target_js);
  JS_FreeValue(ctx, ev);
  JS_FreeValue(ctx, state_arr);

  if (!out.ok) return out;

  // Default actions when not prevented
  if (is_down && !default_prevented) {
    if (key_event.key == "Tab" || key_event.key == "ISO_Left_Tab") {
      bool backward = key_event.shift || key_event.key == "ISO_Left_Tab";
      auto tab_res = advance_tab_focus(target, backward, /*report_errors=*/false);
      if (!tab_res.ok) return tab_res;
    } else if (key_event.key == "Escape" && !modal_overlays.empty()) {
      NodeId top_ov = modal_overlays.back().overlay_id;
      if (auto dit = dismiss_handlers.find(top_ov); dit != dismiss_handlers.end()) {
        JSValueConst fn = get_retained(dit->second);
        if (JS_IsFunction(ctx, fn)) {
          JSValue fn_dup = JS_DupValue(ctx, fn);
          JSValue res = JS_UNDEFINED;
          graph.batch([&]() { res = JS_Call(ctx, fn_dup, JS_UNDEFINED, 0, nullptr); });
          JS_FreeValue(ctx, fn_dup);
          if (JS_IsException(res)) {
            out.ok = false;
            out.error = format_js_exception(ctx);
            return out;
          }
          JS_FreeValue(ctx, res);
        }
      }
    } else if (apply_input_default && has_node_tag(target) && get_node_tag(target) == Tag::Input) {
      auto& ip = input_props[target];
      if (ip.editable) {
        if ((key_event.key == "Enter" || key_event.key == "Return") && !key_event.ctrl &&
            !key_event.shift && !key_event.alt && !key_event.meta) {
          if (auto sit = submit_handlers.find(target); sit != submit_handlers.end()) {
            JSValueConst fn = get_retained(sit->second);
            if (JS_IsFunction(ctx, fn)) {
              JSValue fn_dup = JS_DupValue(ctx, fn);
              JSValue arg = JS_NewStringLen(ctx, ip.value.data(), ip.value.size());
              JSValue res = JS_UNDEFINED;
              graph.batch([&]() { res = JS_Call(ctx, fn_dup, JS_UNDEFINED, 1, &arg); });
              JS_FreeValue(ctx, arg);
              JS_FreeValue(ctx, fn_dup);
              if (JS_IsException(res)) {
                out.ok = false;
                out.error = format_js_exception(ctx);
                return out;
              }
              JS_FreeValue(ctx, res);
            }
          }
        } else if (!key_event.ctrl && !key_event.alt && !key_event.meta) {
          bool text_changed = false;
          if ((key_event.key == "Backspace" || key_event.key == "BackSpace") && !ip.value.empty()) {
            pop_last_utf8_codepoint(ip.value);
            text_changed = true;
          } else if (is_printable_single_codepoint(key_event.key)) {
            ip.value += key_event.key;
            text_changed = true;
          }
          if (text_changed) {
            ops.push_back(OpSetInputProps{target, ip});
            if (auto cit = change_text_handlers.find(target); cit != change_text_handlers.end()) {
              JSValueConst fn = get_retained(cit->second);
              if (JS_IsFunction(ctx, fn)) {
                JSValue fn_dup = JS_DupValue(ctx, fn);
                JSValue arg = JS_NewStringLen(ctx, ip.value.data(), ip.value.size());
                JSValue res = JS_UNDEFINED;
                graph.batch([&]() { res = JS_Call(ctx, fn_dup, JS_UNDEFINED, 1, &arg); });
                JS_FreeValue(ctx, arg);
                JS_FreeValue(ctx, fn_dup);
                if (JS_IsException(res)) {
                  out.ok = false;
                  out.error = format_js_exception(ctx);
                  return out;
                }
                JS_FreeValue(ctx, res);
              }
            }
          }
        }
      }
    }
  }

  JsEvalResult drained = drain_fn();
  if (!drained.ok) return drained;
  return out;
}

JsEvalResult JsRuntime::dispatch_key_down(NodeId node_id,
                                          const KeyEvent& key_event,
                                          bool apply_input_default) {
  return impl_->dispatch_key_event(
      node_id, key_event, /*is_down=*/true, apply_input_default, [this]() { return drain_jobs(); });
}

JsEvalResult JsRuntime::dispatch_key_up(NodeId node_id, const KeyEvent& key_event) {
  return impl_->dispatch_key_event(
      node_id, key_event, /*is_down=*/false, /*apply_input_default=*/false, [this]() {
        return drain_jobs();
      });
}

JsEvalResult JsRuntime::dispatch_pointer_down(NodeId node_id, const PointerEvent& event) {
  auto it = impl_->pointer_down_handlers.find(node_id);
  if (it == impl_->pointer_down_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue ev = impl_->make_pointer_event_js(node_id, event);
  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &ev); });
  JS_FreeValue(impl_->ctx, ev);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_pointer_move(NodeId node_id, const PointerEvent& event) {
  NodeId cap_id = impl_->pointer_capture_target(event.pointer_id);
  NodeId target_id = (cap_id != kInvalidNodeId) ? cap_id : node_id;
  if (target_id == kInvalidNodeId) return JsEvalResult{true, {}};

  auto it = impl_->pointer_move_handlers.find(target_id);
  if (it == impl_->pointer_move_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue ev = impl_->make_pointer_event_js(target_id, event);
  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &ev); });
  JS_FreeValue(impl_->ctx, ev);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_pointer_up(NodeId node_id, const PointerEvent& event) {
  NodeId cap_id = impl_->pointer_capture_target(event.pointer_id);
  NodeId target_id = (cap_id != kInvalidNodeId) ? cap_id : node_id;

  JsEvalResult eval_res{true, {}};
  if (target_id != kInvalidNodeId) {
    auto it = impl_->pointer_up_handlers.find(target_id);
    if (it != impl_->pointer_up_handlers.end()) {
      JSValueConst fn = impl_->get_retained(it->second);
      if (JS_IsFunction(impl_->ctx, fn)) {
        JSValue ev = impl_->make_pointer_event_js(target_id, event);
        JSValue res = JS_UNDEFINED;
        impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &ev); });
        JS_FreeValue(impl_->ctx, ev);
        if (JS_IsException(res)) {
          eval_res = JsEvalResult{false, format_js_exception(impl_->ctx)};
        } else {
          JS_FreeValue(impl_->ctx, res);
          eval_res = drain_jobs();
        }
      }
    }
  }

  // W3C Pointer Events implicit release after pointerup (even if no onPointerUp handler ran).
  if (auto cit = impl_->pointer_captures.find(event.pointer_id);
      cit != impl_->pointer_captures.end()) {
    NodeId released_id = cit->second;
    impl_->pointer_captures.erase(cit);
    impl_->ops.push_back(OpSetPointerCapture{released_id, event.pointer_id, false});
  }

  return eval_res;
}

NodeId JsRuntime::pointer_capture_target(int32_t pointer_id) const noexcept {
  return impl_->pointer_capture_target(pointer_id);
}

JsEvalResult JsRuntime::dispatch_context_menu(NodeId node_id, const ContextMenuEvent& event) {
  auto it = impl_->context_menu_handlers.find(node_id);
  if (it == impl_->context_menu_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue ev = JS_NewObject(impl_->ctx);
  JS_DefinePropertyValueStr(impl_->ctx, ev, "x", JS_NewFloat64(impl_->ctx, event.x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(impl_->ctx, ev, "y", JS_NewFloat64(impl_->ctx, event.y), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "clientX", JS_NewFloat64(impl_->ctx, event.client_x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "clientY", JS_NewFloat64(impl_->ctx, event.client_y), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "ctrl", JS_NewBool(impl_->ctx, event.ctrl ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "shift", JS_NewBool(impl_->ctx, event.shift ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "alt", JS_NewBool(impl_->ctx, event.alt ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "meta", JS_NewBool(impl_->ctx, event.meta ? 1 : 0), JS_PROP_C_W_E);

  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &ev); });
  JS_FreeValue(impl_->ctx, ev);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_file_drop(NodeId node_id, const FileDropEvent& event) {
  auto it = impl_->file_drop_handlers.find(node_id);
  if (it == impl_->file_drop_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue ev = JS_NewObject(impl_->ctx);
  JSValue paths = JS_NewArray(impl_->ctx);
  for (uint32_t i = 0; i < event.paths.size(); ++i) {
    JS_SetPropertyUint32(impl_->ctx,
                         paths,
                         i,
                         JS_NewStringLen(impl_->ctx, event.paths[i].data(), event.paths[i].size()));
  }
  JSValue uris = JS_NewArray(impl_->ctx);
  for (uint32_t i = 0; i < event.uris.size(); ++i) {
    JS_SetPropertyUint32(impl_->ctx,
                         uris,
                         i,
                         JS_NewStringLen(impl_->ctx, event.uris[i].data(), event.uris[i].size()));
  }
  JS_DefinePropertyValueStr(impl_->ctx, ev, "paths", paths, JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(impl_->ctx, ev, "uris", uris, JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(impl_->ctx, ev, "x", JS_NewFloat64(impl_->ctx, event.x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(impl_->ctx, ev, "y", JS_NewFloat64(impl_->ctx, event.y), JS_PROP_C_W_E);

  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &ev); });
  JS_FreeValue(impl_->ctx, ev);
  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::fire_timer(uint32_t timer_id) {
  auto it = impl_->timers.find(timer_id);
  if (it == impl_->timers.end()) return JsEvalResult{true, {}};

  uint32_t fn_h = it->second.fn_handle;
  bool repeat = it->second.repeat;
  JSValue fn_dup = JS_DupValue(impl_->ctx, impl_->get_retained(fn_h));

  if (!repeat) {
    impl_->timers.erase(it);
    impl_->release(fn_h);
  }

  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn_dup, JS_UNDEFINED, 0, nullptr); });
  JS_FreeValue(impl_->ctx, fn_dup);

  if (JS_IsException(res)) return JsEvalResult{false, format_js_exception(impl_->ctx)};
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::settle_promise(uint64_t promise_id, const NativeAsyncResult& result) {
  impl_->graph.batch([&]() { impl_->settle_promise_internal(promise_id, result); });
  return drain_jobs();
}

JsEvalResult JsRuntime::settle_desktop_promise(uint64_t promise_id,
                                               const DesktopAsyncResult& result) {
  impl_->graph.batch([&]() { impl_->settle_desktop_promise_internal(promise_id, result); });
  return drain_jobs();
}

JsEvalResult JsRuntime::settle_fetch(uint64_t promise_id, const HttpResponse& response) {
  auto it = impl_->pending_promises.find(promise_id);
  if (it == impl_->pending_promises.end()) return JsEvalResult{true, {}};
  uint32_t res_h = it->second.resolve_handle;
  uint32_t rej_h = it->second.reject_handle;
  impl_->pending_promises.erase(it);

  JSContext* ctx = impl_->ctx;
  impl_->graph.batch([&]() {
    if (!response.error.empty()) {
      JSValue err = JS_NewError(ctx);
      JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, response.error.c_str()));
      JSValue r = JS_Call(ctx, impl_->get_retained(rej_h), JS_UNDEFINED, 1, &err);
      JS_FreeValue(ctx, r);
      JS_FreeValue(ctx, err);
    } else {
      JSValue resp_obj = JS_NewObject(ctx);
      JS_DefinePropertyValueStr(
          ctx, resp_obj, "ok", JS_NewBool(ctx, response.ok ? 1 : 0), JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(
          ctx, resp_obj, "status", JS_NewInt32(ctx, response.status), JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(ctx,
                                resp_obj,
                                "statusText",
                                JS_NewString(ctx, response.status_text.c_str()),
                                JS_PROP_C_W_E);

      JSValue hdrs = JS_NewObject(ctx);
      for (const auto& [k, v] : response.headers) {
        JS_SetPropertyStr(ctx, hdrs, k.c_str(), JS_NewString(ctx, v.c_str()));
      }
      JS_DefinePropertyValueStr(ctx, resp_obj, "headers", hdrs, JS_PROP_C_W_E);

      JSValue body_str = JS_NewStringLen(ctx, response.body.data(), response.body.size());
      JSValue text_fn = JS_NewCFunctionData(
          ctx,
          [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
            JSValue resolving[2];
            JSValue p = JS_NewPromiseCapability(c, resolving);
            if (!JS_IsException(p)) {
              JSValue r = JS_Call(c, resolving[0], JS_UNDEFINED, 1, &d[0]);
              JS_FreeValue(c, r);
              JS_FreeValue(c, resolving[0]);
              JS_FreeValue(c, resolving[1]);
            }
            return p;
          },
          0,
          0,
          1,
          &body_str);
      JSValue json_fn = JS_NewCFunctionData(
          ctx,
          [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
            JSValue resolving[2];
            JSValue p = JS_NewPromiseCapability(c, resolving);
            if (!JS_IsException(p)) {
              size_t len = 0;
              const char* s = JS_ToCStringLen(c, &len, d[0]);
              JSValue parsed = s ? JS_ParseJSON(c, s, len, "<fetch>") : JS_EXCEPTION;
              JS_FreeCString(c, s);
              if (JS_IsException(parsed)) {
                JSValue exc = JS_GetException(c);
                JSValue r = JS_Call(c, resolving[1], JS_UNDEFINED, 1, &exc);
                JS_FreeValue(c, r);
                JS_FreeValue(c, exc);
              } else {
                JSValue r = JS_Call(c, resolving[0], JS_UNDEFINED, 1, &parsed);
                JS_FreeValue(c, r);
                JS_FreeValue(c, parsed);
              }
              JS_FreeValue(c, resolving[0]);
              JS_FreeValue(c, resolving[1]);
            }
            return p;
          },
          0,
          0,
          1,
          &body_str);
      JS_FreeValue(ctx, body_str);

      JS_DefinePropertyValueStr(ctx, resp_obj, "text", text_fn, JS_PROP_C_W_E);
      JS_DefinePropertyValueStr(ctx, resp_obj, "json", json_fn, JS_PROP_C_W_E);

      JSValue r = JS_Call(ctx, impl_->get_retained(res_h), JS_UNDEFINED, 1, &resp_obj);
      JS_FreeValue(ctx, r);
      JS_FreeValue(ctx, resp_obj);
    }
  });

  impl_->release(res_h);
  impl_->release(rej_h);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_ws_event(const WsEvent& event) {
  auto res = impl_->dispatch_ws_event_internal(event);
  if (!res.ok) return res;
  return drain_jobs();
}

JsEvalResult JsRuntime::drain_jobs() {
  JSContext* job_ctx = nullptr;
  for (;;) {
    int err = JS_ExecutePendingJob(impl_->rt, &job_ctx);
    if (err == 0) break;
    if (err < 0) {
      return JsEvalResult{false, format_js_exception(job_ctx ? job_ctx : impl_->ctx)};
    }
  }
  return JsEvalResult{true, {}};
}

std::vector<Op> JsRuntime::take_ops() {
  std::vector<Op> out;
  out.swap(impl_->ops);
  if (!impl_->pending_free_node_ids.empty()) {
    impl_->free_node_ids.insert(impl_->free_node_ids.end(),
                                impl_->pending_free_node_ids.begin(),
                                impl_->pending_free_node_ids.end());
    impl_->pending_free_node_ids.clear();
  }
  return out;
}

bool JsRuntime::has_dynamic_lists() const noexcept {
  return impl_->dynamic_list_count > 0;
}

bool JsRuntime::sync_list_layouts(const std::function<std::optional<Bounds>(NodeId)>& get_frame) {
  if (impl_->dynamic_list_count == 0) return false;
  return impl_->sync_variable_list_layouts(get_frame);
}

void JsRuntime::set_log_sink(LogSink sink) {
  impl_->log_sink = std::move(sink);
}

uint32_t JsRuntime::allocated_node_count() const noexcept {
  return impl_->total_allocated_nodes;
}

NodeId JsRuntime::focused_node() const noexcept {
  return impl_->focused_node;
}

void JsRuntime::sync_input_value(NodeId id, std::string_view value) {
  if (impl_->has_node_tag(id) && impl_->get_node_tag(id) == Tag::Input) {
    impl_->input_props[id].value.assign(value);
  }
}

}  // namespace cppsh
