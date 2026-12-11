#include "cppsh/js/runtime.hpp"

#include "protocol.hpp"

#include <quickjs.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <utility>

namespace cppsh {

namespace {

constexpr const char* kGcRootProp = "__cppsh_gc_root__";

std::string js_to_std_string(JSContext* ctx, JSValueConst val) {
  size_t len = 0;
  const char* s = JS_ToCStringLen(ctx, &len, val);
  if (!s) return {};
  std::string out(s, len);
  JS_FreeCString(ctx, s);
  return out;
}

std::string format_js_exception(JSContext* ctx) {
  JSValue exc = JS_GetException(ctx);
  std::string msg = js_to_std_string(ctx, exc);
  if (JS_IsObject(exc)) {
    JSValue stack = JS_GetPropertyStr(ctx, exc, "stack");
    if (!JS_IsUndefined(stack) && !JS_IsNull(stack)) {
      std::string st = js_to_std_string(ctx, stack);
      if (!st.empty()) {
        msg += "\n";
        msg += st;
      }
    }
    JS_FreeValue(ctx, stack);
  }
  JS_FreeValue(ctx, exc);
  return msg;
}

bool js_strict_equal(JSContext* ctx, JSValueConst a, JSValueConst b) {
  return JS_IsStrictEqual(ctx, a, b);
}

}  // namespace

struct JsRuntime::Impl {
  struct ChildSlot {
    bool is_dynamic = false;
    NodeId static_node = kInvalidNodeId;
    std::vector<NodeId> dynamic_nodes;
    NodeId dynamic_text_node = kInvalidNodeId;
  };

  struct ParentChildren {
    std::vector<ChildSlot> slots;
  };

  struct EachRow {
    std::string key;
    OwnerId owner{};
    SignalId item_sig{};
    SignalId index_sig{};
    uint32_t item_fn_handle = 0;
    uint32_t index_fn_handle = 0;
    uint32_t result_handle = 0;
  };

  struct EachState {
    uint32_t list_accessor_handle = 0;
    uint32_t map_fn_handle = 0;
    uint32_t key_fn_handle = 0;
    std::vector<EachRow> rows;
    bool disposed = false;
  };

  struct CondState {
    uint32_t when_accessor_handle = 0;
    uint32_t then_handle = 0;
    uint32_t else_handle = 0;
    bool initialized = false;
    bool last_truthy = false;
    OwnerId branch_owner{};
    uint32_t result_handle = 0;
    bool disposed = false;
  };

  JSRuntime* rt = nullptr;
  JSContext* ctx = nullptr;
  JSClassID node_class_id = 0;
  JSClassID gc_root_class_id = 0;
  JSValue gc_root = JS_UNDEFINED;

  std::string base_dir;
  ReactiveGraph graph;
  std::optional<OwnerId> mount_owner;

  std::vector<JSValue> signal_values;
  std::vector<JSValue> retained;
  std::vector<uint32_t> free_retained;

  NodeId next_node_id = kRootNodeId + 1;
  std::unordered_map<NodeId, EventMask> event_masks;
  std::unordered_map<NodeId, uint32_t> press_handlers;
  std::unordered_map<NodeId, uint32_t> change_text_handlers;
  std::unordered_map<NodeId, uint32_t> submit_handlers;
  std::unordered_map<NodeId, uint32_t> scroll_handlers;
  std::unordered_map<NodeId, ScrollConfig> scroll_configs;
  std::unordered_map<NodeId, InputProps> input_props;
  std::unordered_map<NodeId, ImageProps> image_props;
  std::unordered_map<NodeId, ParentChildren> parent_children;
  std::unordered_map<NodeId, Tag> node_tags;

  std::vector<std::unique_ptr<EachState>> each_states;
  std::vector<std::unique_ptr<CondState>> cond_states;

  std::vector<Op> ops;
  LogSink log_sink;

  // ---- Retained JSValue handles ----
  uint32_t retain(JSValueConst val) {
    JSValue dup = JS_DupValue(ctx, val);
    if (!free_retained.empty()) {
      uint32_t idx = free_retained.back();
      free_retained.pop_back();
      retained[idx] = dup;
      return idx + 1;
    }
    retained.push_back(dup);
    return static_cast<uint32_t>(retained.size());
  }

  JSValueConst get_retained(uint32_t handle) const noexcept {
    if (handle == 0 || handle > retained.size()) return JS_UNDEFINED;
    return retained[handle - 1];
  }

  void set_retained(uint32_t& handle, JSValueConst val) {
    if (handle == 0) {
      handle = retain(val);
      return;
    }
    JS_FreeValue(ctx, retained[handle - 1]);
    retained[handle - 1] = JS_DupValue(ctx, val);
  }

  void release(uint32_t& handle) {
    if (handle == 0 || handle > retained.size()) return;
    uint32_t idx = handle - 1;
    JS_FreeValue(ctx, retained[idx]);
    retained[idx] = JS_UNDEFINED;
    free_retained.push_back(idx);
    handle = 0;
  }

  void release_handler(std::unordered_map<NodeId, uint32_t>& map, NodeId id) {
    if (auto it = map.find(id); it != map.end()) {
      uint32_t h = it->second;
      map.erase(it);
      release(h);
    }
  }

  void set_event_handler(std::unordered_map<NodeId, uint32_t>& map,
                         NodeId id,
                         uint32_t flag,
                         JSValueConst val) {
    auto& mask = event_masks[id];
    if (JS_IsFunction(ctx, val)) {
      auto it = map.find(id);
      if (it != map.end()) {
        set_retained(it->second, val);
      } else {
        map[id] = retain(val);
      }
      mask.set(flag, true);
    } else {
      release_handler(map, id);
      mask.set(flag, false);
    }
    ops.push_back(OpSetEventMask{id, mask});
  }

  // ---- Node helpers ----
  NodeId alloc_node_id() noexcept { return next_node_id++; }

  JSValue wrap_node(NodeId id) {
    JSValue obj = JS_NewObjectClass(ctx, static_cast<int>(node_class_id));
    if (JS_IsException(obj)) return obj;
    JS_SetOpaque(obj, reinterpret_cast<void*>(static_cast<uintptr_t>(id)));
    return obj;
  }

  NodeId unwrap_node(JSValueConst val) const noexcept {
    if (!JS_IsObject(val)) return kInvalidNodeId;
    void* p = JS_GetOpaque(val, node_class_id);
    if (!p) return kInvalidNodeId;
    return static_cast<NodeId>(reinterpret_cast<uintptr_t>(p));
  }

  void destroy_node_subtree(NodeId id) {
    if (id == kInvalidNodeId || id == kRootNodeId) return;
    release_handler(press_handlers, id);
    release_handler(change_text_handlers, id);
    release_handler(submit_handlers, id);
    release_handler(scroll_handlers, id);
    event_masks.erase(id);
    scroll_configs.erase(id);
    input_props.erase(id);
    image_props.erase(id);

    if (auto pit = parent_children.find(id); pit != parent_children.end()) {
      auto entries = std::move(pit->second.slots);
      parent_children.erase(pit);
      for (const auto& entry : entries) {
        if (!entry.is_dynamic) {
          destroy_node_subtree(entry.static_node);
        } else {
          for (NodeId cid : entry.dynamic_nodes) {
            destroy_node_subtree(cid);
          }
          if (entry.dynamic_text_node != kInvalidNodeId) {
            destroy_node_subtree(entry.dynamic_text_node);
          }
        }
      }
    }
    node_tags.erase(id);
    ops.push_back(OpDestroyNode{id});
  }

  void dispose_each_row(EachRow& row) {
    if (row.result_handle != 0) {
      JSValueConst rv = get_retained(row.result_handle);
      if (NodeId nid = unwrap_node(rv); nid != kInvalidNodeId) {
        destroy_node_subtree(nid);
      }
    }
    if (row.owner.valid()) graph.dispose_owner(row.owner);
    graph.dispose_signal(row.item_sig);
    graph.dispose_signal(row.index_sig);
    release(row.item_fn_handle);
    release(row.index_fn_handle);
    release(row.result_handle);
  }

  void set_signal_val(SignalId id, JSValueConst val) {
    if (id.index >= signal_values.size()) {
      size_t old_sz = signal_values.size();
      signal_values.resize(static_cast<size_t>(id.index) + 1, JS_UNDEFINED);
      for (size_t i = old_sz; i < signal_values.size(); ++i) {
        signal_values[i] = JS_UNDEFINED;
      }
    }
    JS_FreeValue(ctx, signal_values[id.index]);
    signal_values[id.index] = JS_DupValue(ctx, val);
  }

  JSValueConst get_signal_val(SignalId id) const noexcept {
    if (id.index >= signal_values.size()) return JS_UNDEFINED;
    return signal_values[id.index];
  }

  JSValue make_signal_js(SignalId id, JSValueConst initial) {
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

  // ---- Child insertion helpers ----
  void collect_value_nodes(JSValueConst val, std::vector<NodeId>& out) {
    if (JS_IsNull(val) || JS_IsUndefined(val) || JS_IsBool(val)) {
      return;
    }
    if (NodeId nid = unwrap_node(val); nid != kInvalidNodeId) {
      out.push_back(nid);
      return;
    }
    if (JS_IsArray(val)) {
      JSValue len_val = JS_GetPropertyStr(ctx, val, "length");
      uint32_t len = 0;
      JS_ToUint32(ctx, &len, len_val);
      JS_FreeValue(ctx, len_val);
      for (uint32_t i = 0; i < len; ++i) {
        JSValue item = JS_GetPropertyUint32(ctx, val, i);
        collect_value_nodes(item, out);
        JS_FreeValue(ctx, item);
      }
      return;
    }
    if (JS_IsFunction(ctx, val)) {
      JSValue res = JS_Call(ctx, val, JS_UNDEFINED, 0, nullptr);
      if (!JS_IsException(res)) {
        collect_value_nodes(res, out);
      }
      JS_FreeValue(ctx, res);
      return;
    }
    std::string text = js_to_std_string(ctx, val);
    NodeId tid = alloc_node_id();
    ops.push_back(OpCreateText{tid, std::move(text)});
    out.push_back(tid);
  }

  NodeId find_next_anchor(NodeId parent_id, size_t after_slot_index) const {
    auto it = parent_children.find(parent_id);
    if (it == parent_children.end()) return kInvalidNodeId;
    const auto& slots = it->second.slots;
    for (size_t i = after_slot_index + 1; i < slots.size(); ++i) {
      const auto& s = slots[i];
      if (!s.is_dynamic) {
        if (s.static_node != kInvalidNodeId) return s.static_node;
      } else {
        if (!s.dynamic_nodes.empty()) return s.dynamic_nodes.front();
      }
    }
    return kInvalidNodeId;
  }

  void append_static_child(NodeId parent_id, JSValueConst child_val) {
    if (JS_IsNull(child_val) || JS_IsUndefined(child_val) || JS_IsBool(child_val)) {
      return;
    }
    if (JS_IsFunction(ctx, child_val)) {
      insert_dynamic_child(parent_id, child_val);
      return;
    }
    std::vector<NodeId> nodes;
    collect_value_nodes(child_val, nodes);
    auto& pc = parent_children[parent_id];
    for (NodeId nid : nodes) {
      pc.slots.push_back(ChildSlot{false, nid, {}, kInvalidNodeId});
      ops.push_back(OpInsertChild{parent_id, nid, kInvalidNodeId});
    }
  }

  void insert_dynamic_child(NodeId parent_id, JSValueConst accessor_val) {
    if (!JS_IsFunction(ctx, accessor_val)) {
      append_static_child(parent_id, accessor_val);
      return;
    }

    auto& pc = parent_children[parent_id];
    size_t slot_index = pc.slots.size();
    pc.slots.push_back(ChildSlot{true, kInvalidNodeId, {}, kInvalidNodeId});

    uint32_t fn_handle = retain(accessor_val);
    graph.on_cleanup([this, fn_handle]() mutable { release(fn_handle); });

    graph.create_effect([this, parent_id, slot_index, fn_handle]() {
      JSValueConst fn = get_retained(fn_handle);
      if (!JS_IsFunction(ctx, fn)) return;

      JSValue val = JS_Call(ctx, fn, JS_UNDEFINED, 0, nullptr);
      if (JS_IsException(val)) {
        std::string err = format_js_exception(ctx);
        if (log_sink) {
          log_sink("error", err);
        } else {
          std::fprintf(stderr, "[cppsh-js] insert effect error: %s\n", err.c_str());
        }
        JS_FreeValue(ctx, val);
        return;
      }

      while (JS_IsFunction(ctx, val)) {
        JSValue next = JS_Call(ctx, val, JS_UNDEFINED, 0, nullptr);
        JS_FreeValue(ctx, val);
        if (JS_IsException(next)) {
          std::string err = format_js_exception(ctx);
          if (log_sink) log_sink("error", err);
          JS_FreeValue(ctx, next);
          return;
        }
        val = next;
      }

      auto pit = parent_children.find(parent_id);
      if (pit == parent_children.end() || slot_index >= pit->second.slots.size()) {
        JS_FreeValue(ctx, val);
        return;
      }

      auto& slot = pit->second.slots[slot_index];
      NodeId anchor = find_next_anchor(parent_id, slot_index);

      if (JS_IsString(val) || JS_IsNumber(val)) {
        std::string text = js_to_std_string(ctx, val);
        JS_FreeValue(ctx, val);

        for (NodeId old_id : slot.dynamic_nodes) {
          if (old_id != slot.dynamic_text_node) {
            ops.push_back(OpRemoveChild{parent_id, old_id});
          }
        }

        if (slot.dynamic_text_node == kInvalidNodeId) {
          NodeId tid = alloc_node_id();
          slot.dynamic_text_node = tid;
          ops.push_back(OpCreateText{tid, std::move(text)});
          ops.push_back(OpInsertChild{parent_id, tid, anchor});
          slot.dynamic_nodes = {tid};
        } else {
          ops.push_back(OpSetText{slot.dynamic_text_node, std::move(text)});
          if (slot.dynamic_nodes.size() != 1 || slot.dynamic_nodes[0] != slot.dynamic_text_node) {
            ops.push_back(OpInsertChild{parent_id, slot.dynamic_text_node, anchor});
            slot.dynamic_nodes = {slot.dynamic_text_node};
          }
        }
        return;
      }

      std::vector<NodeId> new_nodes;
      if (!JS_IsNull(val) && !JS_IsUndefined(val) && !JS_IsBool(val)) {
        collect_value_nodes(val, new_nodes);
      }
      JS_FreeValue(ctx, val);

      for (NodeId old_id : slot.dynamic_nodes) {
        if (std::find(new_nodes.begin(), new_nodes.end(), old_id) == new_nodes.end()) {
          ops.push_back(OpRemoveChild{parent_id, old_id});
        }
      }

      if (slot.dynamic_nodes != new_nodes) {
        for (NodeId nid : new_nodes) {
          ops.push_back(OpInsertChild{parent_id, nid, anchor});
        }
        slot.dynamic_nodes = std::move(new_nodes);
      }
    });
  }

  std::string resolve_asset_path(const std::string& raw) const {
    if (raw.empty()) return {};
    std::filesystem::path p(raw);
    if (p.is_absolute() || base_dir.empty()) {
      return raw;
    }
    return (std::filesystem::path(base_dir) / p).lexically_normal().string();
  }

  void apply_prop(NodeId id, std::string_view key, JSValueConst val) {
    if (key == "style") {
      Style style = detail::decode_style_object(ctx, val);
      ops.push_back(OpSetStyle{id, std::move(style)});
      return;
    }

    if (key == "onPress") {
      set_event_handler(press_handlers, id, EventMask::kPress, val);
      return;
    }
    if (key == "onChangeText") {
      set_event_handler(change_text_handlers, id, EventMask::kChangeText, val);
      return;
    }
    if (key == "onSubmit") {
      set_event_handler(submit_handlers, id, EventMask::kSubmit, val);
      return;
    }
    if (key == "onScroll") {
      set_event_handler(scroll_handlers, id, EventMask::kScroll, val);
      return;
    }

    if (key == "children") {
      if (JS_IsFunction(ctx, val)) {
        insert_dynamic_child(id, val);
      } else {
        append_static_child(id, val);
      }
      return;
    }

    auto tag_it = node_tags.find(id);
    Tag tag = (tag_it != node_tags.end()) ? tag_it->second : Tag::View;

    if (tag == Tag::Scroll) {
      auto& cfg = scroll_configs[id];
      if (key == "horizontal") {
        cfg.horizontal = JS_ToBool(ctx, val) > 0;
        ops.push_back(OpSetScrollConfig{id, cfg});
      } else if (key == "showsIndicator") {
        cfg.shows_indicator = JS_ToBool(ctx, val) > 0;
        ops.push_back(OpSetScrollConfig{id, cfg});
      }
      return;
    }

    if (tag == Tag::Input) {
      auto& ip = input_props[id];
      bool changed = false;
      if (key == "value") {
        ip.value = (JS_IsNull(val) || JS_IsUndefined(val)) ? "" : js_to_std_string(ctx, val);
        changed = true;
      } else if (key == "placeholder") {
        ip.placeholder = (JS_IsNull(val) || JS_IsUndefined(val)) ? "" : js_to_std_string(ctx, val);
        changed = true;
      } else if (key == "editable") {
        ip.editable = JS_ToBool(ctx, val) > 0;
        changed = true;
      } else if (key == "secureTextEntry") {
        ip.secure_text_entry = JS_ToBool(ctx, val) > 0;
        changed = true;
      } else if (key == "placeholderTextColor" && JS_IsString(val)) {
        if (auto c = Color::parse(js_to_std_string(ctx, val))) {
          ip.placeholder_color = *c;
          changed = true;
        }
      }
      if (changed) {
        ops.push_back(OpSetInputProps{id, ip});
      }
      return;
    }

    if (tag == Tag::Image) {
      auto& img = image_props[id];
      bool changed = false;
      if (key == "source") {
        std::string raw;
        if (JS_IsString(val)) {
          raw = js_to_std_string(ctx, val);
        } else if (JS_IsObject(val) && !JS_IsNull(val)) {
          JSValue uri = JS_GetPropertyStr(ctx, val, "uri");
          if (JS_IsString(uri)) raw = js_to_std_string(ctx, uri);
          JS_FreeValue(ctx, uri);
        }
        img.source = resolve_asset_path(raw);
        changed = true;
      } else if (key == "resizeMode" && JS_IsString(val)) {
        std::string m = js_to_std_string(ctx, val);
        if (m == "cover") img.resize_mode = ResizeMode::Cover;
        else if (m == "contain") img.resize_mode = ResizeMode::Contain;
        else if (m == "stretch") img.resize_mode = ResizeMode::Stretch;
        else if (m == "center") img.resize_mode = ResizeMode::Center;
        changed = true;
      }
      if (changed) {
        ops.push_back(OpSetImageProps{id, img});
      }
      return;
    }
  }

  // ---- GC mark callback ----
  static void gc_root_mark(JSRuntime* rt, JSValueConst /*val*/, JS_MarkFunc* mark_func) {
    auto* self = static_cast<Impl*>(JS_GetRuntimeOpaque(rt));
    if (!self) return;
    for (JSValueConst v : self->signal_values) {
      if (!JS_IsUndefined(v)) JS_MarkValue(rt, v, mark_func);
    }
    for (JSValueConst v : self->retained) {
      if (!JS_IsUndefined(v)) JS_MarkValue(rt, v, mark_func);
    }
  }

  static void node_finalizer(JSRuntime* /*rt*/, JSValue /*val*/) {}

  static Impl* from_ctx(JSContext* ctx) noexcept {
    return static_cast<Impl*>(JS_GetContextOpaque(ctx));
  }

  static JSValue js_console_log(JSContext* ctx,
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

  // ---- Reactive JS bindings ----
  static JSValue js_signal_get(JSContext* ctx,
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

  static JSValue js_signal_set(JSContext* ctx,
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

  static JSValue js_signal_update(JSContext* ctx,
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

  static JSValue js_signal(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    SignalId id = self->graph.create_signal();
    JSValueConst init = (argc > 0) ? argv[0] : JS_UNDEFINED;
    return self->make_signal_js(id, init);
  }

  static JSValue js_computed(JSContext* ctx,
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
        std::string err = format_js_exception(self->ctx);
        if (self->log_sink) self->log_sink("error", err);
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
        [](JSContext* c,
           JSValueConst /*this_val*/,
           int /*argc*/,
           JSValueConst* /*argv*/,
           int /*magic*/,
           JSValue* d) -> JSValue {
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

  static JSValue js_effect(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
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
        std::string err = format_js_exception(self->ctx);
        if (self->log_sink) self->log_sink("error", err);
      }
      JS_FreeValue(self->ctx, res);
    });
    return JS_UNDEFINED;
  }

  static JSValue js_batch(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
      return JS_ThrowTypeError(ctx, "batch expects a function");
    }
    JSValue res = JS_UNDEFINED;
    self->graph.batch([&]() { res = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, nullptr); });
    return res;
  }

  static JSValue js_untracked(JSContext* ctx,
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

  static JSValue js_cleanup(JSContext* ctx,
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
          std::string err = format_js_exception(self->ctx);
          if (self->log_sink) self->log_sink("error", err);
        }
        JS_FreeValue(self->ctx, res);
      }
      self->release(fn_handle);
    });
    return JS_UNDEFINED;
  }

  static JSValue js_mount(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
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

  // ---- cppsh:rt native renderer bindings ----
  static JSValue js_rt_element(JSContext* ctx,
                               JSValueConst /*this_val*/,
                               int argc,
                               JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "element expects a tag name");
    std::string tag_name = js_to_std_string(ctx, argv[0]);
    Tag tag = Tag::View;
    if (tag_name == "view") tag = Tag::View;
    else if (tag_name == "text") tag = Tag::Text;
    else if (tag_name == "scroll") tag = Tag::Scroll;
    else if (tag_name == "input") tag = Tag::Input;
    else if (tag_name == "image") tag = Tag::Image;
    else return JS_ThrowTypeError(ctx, "unknown host element tag: %s", tag_name.c_str());

    NodeId id = self->alloc_node_id();
    self->node_tags[id] = tag;
    self->ops.push_back(OpCreateElement{id, tag});
    return self->wrap_node(id);
  }

  static JSValue js_rt_text(JSContext* ctx,
                            JSValueConst /*this_val*/,
                            int argc,
                            JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    std::string str = (argc > 0) ? js_to_std_string(ctx, argv[0]) : std::string{};
    NodeId id = self->alloc_node_id();
    self->ops.push_back(OpCreateText{id, std::move(str)});
    return self->wrap_node(id);
  }

  static JSValue js_rt_append(JSContext* ctx,
                              JSValueConst /*this_val*/,
                              int argc,
                              JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 2) return JS_UNDEFINED;
    NodeId parent = self->unwrap_node(argv[0]);
    if (parent == kInvalidNodeId) return JS_ThrowTypeError(ctx, "append: invalid parent node");
    self->append_static_child(parent, argv[1]);
    return JS_UNDEFINED;
  }

  static JSValue js_rt_insert(JSContext* ctx,
                              JSValueConst /*this_val*/,
                              int argc,
                              JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 2) return JS_UNDEFINED;
    NodeId parent = self->unwrap_node(argv[0]);
    if (parent == kInvalidNodeId) return JS_ThrowTypeError(ctx, "insert: invalid parent node");
    self->insert_dynamic_child(parent, argv[1]);
    return JS_UNDEFINED;
  }

  static JSValue js_rt_prop(JSContext* ctx,
                            JSValueConst /*this_val*/,
                            int argc,
                            JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 3) return JS_UNDEFINED;
    NodeId id = self->unwrap_node(argv[0]);
    if (id == kInvalidNodeId) return JS_ThrowTypeError(ctx, "prop: invalid node");
    std::string key = js_to_std_string(ctx, argv[1]);
    self->apply_prop(id, key, argv[2]);
    return JS_UNDEFINED;
  }

  static JSValue js_rt_bind_prop(JSContext* ctx,
                                 JSValueConst /*this_val*/,
                                 int argc,
                                 JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 3) return JS_UNDEFINED;
    NodeId id = self->unwrap_node(argv[0]);
    if (id == kInvalidNodeId) return JS_ThrowTypeError(ctx, "bindProp: invalid node");
    std::string key = js_to_std_string(ctx, argv[1]);
    if (!JS_IsFunction(ctx, argv[2])) {
      self->apply_prop(id, key, argv[2]);
      return JS_UNDEFINED;
    }
    uint32_t fn_handle = self->retain(argv[2]);
    self->graph.on_cleanup([self, fn_handle]() mutable { self->release(fn_handle); });
    self->graph.create_effect([self, id, key = std::move(key), fn_handle]() {
      JSValueConst fn = self->get_retained(fn_handle);
      JSValue val = JS_Call(self->ctx, fn, JS_UNDEFINED, 0, nullptr);
      if (JS_IsException(val)) {
        std::string err = format_js_exception(self->ctx);
        if (self->log_sink) self->log_sink("error", err);
        JS_FreeValue(self->ctx, val);
        return;
      }
      self->apply_prop(id, key, val);
      JS_FreeValue(self->ctx, val);
    });
    return JS_UNDEFINED;
  }

  static JSValue js_rt_component(JSContext* ctx,
                                 JSValueConst /*this_val*/,
                                 int argc,
                                 JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
      return JS_ThrowTypeError(ctx, "component expects a function");
    }
    JSValue props = (argc >= 2 && !JS_IsUndefined(argv[1])) ? JS_DupValue(ctx, argv[1])
                                                            : JS_NewObject(ctx);
    JSValue res = JS_UNDEFINED;
    self->graph.untracked([&]() { res = JS_Call(ctx, argv[0], JS_UNDEFINED, 1, &props); });
    JS_FreeValue(ctx, props);
    return res;
  }

  static JSValue js_rt_cond(JSContext* ctx,
                            JSValueConst /*this_val*/,
                            int argc,
                            JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 2) return JS_ThrowTypeError(ctx, "cond expects (when, thenFn, elseFn?)");

    auto state = std::make_unique<CondState>();
    CondState* st = state.get();
    st->when_accessor_handle = self->retain(argv[0]);
    st->then_handle = self->retain(argv[1]);
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
      st->else_handle = self->retain(argv[2]);
    }
    self->cond_states.push_back(std::move(state));

    self->graph.on_cleanup([self, st]() {
      st->disposed = true;
      if (st->branch_owner.valid()) {
        self->graph.dispose_owner(st->branch_owner);
        st->branch_owner = OwnerId{};
      }
      self->release(st->when_accessor_handle);
      self->release(st->then_handle);
      self->release(st->else_handle);
      self->release(st->result_handle);
    });

    uintptr_t ptr = reinterpret_cast<uintptr_t>(st);
    JSValue data[2] = {
        JS_NewUint32(ctx, static_cast<uint32_t>(ptr & 0xFFFFFFFFu)),
        JS_NewUint32(ctx, static_cast<uint32_t>((ptr >> 32) & 0xFFFFFFFFu)),
    };
    JSValue accessor = JS_NewCFunctionData(
        ctx,
        [](JSContext* c,
           JSValueConst /*this_val*/,
           int /*argc*/,
           JSValueConst* /*argv*/,
           int /*magic*/,
           JSValue* d) -> JSValue {
          auto* rt_impl = from_ctx(c);
          uint32_t lo = 0, hi = 0;
          JS_ToUint32(c, &lo, d[0]);
          JS_ToUint32(c, &hi, d[1]);
          auto* cst = reinterpret_cast<CondState*>(
              (static_cast<uintptr_t>(hi) << 32) | static_cast<uintptr_t>(lo));
          if (!cst || cst->disposed) return JS_NULL;

          JSValueConst when_fn = rt_impl->get_retained(cst->when_accessor_handle);
          JSValue when_val = JS_IsFunction(c, when_fn)
                                 ? JS_Call(c, when_fn, JS_UNDEFINED, 0, nullptr)
                                 : JS_DupValue(c, when_fn);
          if (JS_IsException(when_val)) return when_val;
          bool truthy = JS_ToBool(c, when_val) > 0;
          JS_FreeValue(c, when_val);

          if (!cst->initialized || cst->last_truthy != truthy) {
            cst->initialized = true;
            cst->last_truthy = truthy;
            if (cst->branch_owner.valid()) {
              rt_impl->graph.dispose_owner(cst->branch_owner);
              cst->branch_owner = OwnerId{};
            }
            if (cst->result_handle != 0) {
              JSValueConst old_v = rt_impl->get_retained(cst->result_handle);
              if (NodeId nid = rt_impl->unwrap_node(old_v); nid != kInvalidNodeId) {
                rt_impl->destroy_node_subtree(nid);
              }
              rt_impl->release(cst->result_handle);
            }

            uint32_t branch_h = truthy ? cst->then_handle : cst->else_handle;
            if (branch_h != 0) {
              cst->branch_owner = rt_impl->graph.create_child_owner(std::nullopt);
              rt_impl->graph.run_with_owner(cst->branch_owner, [&]() {
                JSValueConst branch = rt_impl->get_retained(branch_h);
                JSValue res = JS_UNDEFINED;
                if (JS_IsFunction(c, branch)) {
                  JSValue arg = JS_DupValue(c, when_fn);
                  res = JS_Call(c, branch, JS_UNDEFINED, 1, &arg);
                  JS_FreeValue(c, arg);
                } else {
                  res = JS_DupValue(c, branch);
                }
                if (!JS_IsException(res)) {
                  cst->result_handle = rt_impl->retain(res);
                }
                JS_FreeValue(c, res);
              });
            }
          }
          return cst->result_handle != 0 ? JS_DupValue(c, rt_impl->get_retained(cst->result_handle))
                                         : JS_NULL;
        },
        0,
        0,
        2,
        data);
    JS_FreeValue(ctx, data[0]);
    JS_FreeValue(ctx, data[1]);
    return accessor;
  }

  static JSValue js_rt_each(JSContext* ctx,
                            JSValueConst /*this_val*/,
                            int argc,
                            JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 2 || !JS_IsFunction(ctx, argv[1])) {
      return JS_ThrowTypeError(ctx, "each expects (listAccessor, mapFn, keyFn?)");
    }
    auto state = std::make_unique<EachState>();
    EachState* st = state.get();
    st->list_accessor_handle = self->retain(argv[0]);
    st->map_fn_handle = self->retain(argv[1]);
    if (argc >= 3 && JS_IsFunction(ctx, argv[2])) {
      st->key_fn_handle = self->retain(argv[2]);
    }
    self->each_states.push_back(std::move(state));

    self->graph.on_cleanup([self, st]() {
      st->disposed = true;
      for (auto& row : st->rows) {
        self->dispose_each_row(row);
      }
      st->rows.clear();
      self->release(st->list_accessor_handle);
      self->release(st->map_fn_handle);
      self->release(st->key_fn_handle);
    });

    uintptr_t ptr = reinterpret_cast<uintptr_t>(st);
    JSValue data[2] = {
        JS_NewUint32(ctx, static_cast<uint32_t>(ptr & 0xFFFFFFFFu)),
        JS_NewUint32(ctx, static_cast<uint32_t>((ptr >> 32) & 0xFFFFFFFFu)),
    };
    JSValue accessor = JS_NewCFunctionData(
        ctx,
        [](JSContext* c,
           JSValueConst /*this_val*/,
           int /*argc*/,
           JSValueConst* /*argv*/,
           int /*magic*/,
           JSValue* d) -> JSValue {
          auto* rt_impl = from_ctx(c);
          uint32_t lo = 0, hi = 0;
          JS_ToUint32(c, &lo, d[0]);
          JS_ToUint32(c, &hi, d[1]);
          auto* est = reinterpret_cast<EachState*>(
              (static_cast<uintptr_t>(hi) << 32) | static_cast<uintptr_t>(lo));
          if (!est || est->disposed) return JS_NewArray(c);

          JSValueConst list_acc = rt_impl->get_retained(est->list_accessor_handle);
          JSValue list_val = JS_IsFunction(c, list_acc)
                                 ? JS_Call(c, list_acc, JS_UNDEFINED, 0, nullptr)
                                 : JS_DupValue(c, list_acc);
          if (JS_IsException(list_val)) return list_val;

          uint32_t len = 0;
          if (JS_IsArray(list_val)) {
            JSValue lv = JS_GetPropertyStr(c, list_val, "length");
            JS_ToUint32(c, &len, lv);
            JS_FreeValue(c, lv);
          }

          auto create_row = [&](std::string key, JSValueConst item, uint32_t idx) -> EachRow {
            EachRow row;
            row.key = std::move(key);
            row.owner = rt_impl->graph.create_child_owner(std::nullopt);
            row.item_sig = rt_impl->graph.create_signal();
            row.index_sig = rt_impl->graph.create_signal();
            JSValue item_fn = rt_impl->make_signal_js(row.item_sig, item);
            JSValue idx_val = JS_NewUint32(c, idx);
            JSValue index_fn = rt_impl->make_signal_js(row.index_sig, idx_val);
            JS_FreeValue(c, idx_val);

            row.item_fn_handle = rt_impl->retain(item_fn);
            row.index_fn_handle = rt_impl->retain(index_fn);

            rt_impl->graph.run_with_owner(row.owner, [&]() {
              JSValueConst map_fn = rt_impl->get_retained(est->map_fn_handle);
              JSValue args[2] = {item_fn, index_fn};
              JSValue rendered = JS_Call(c, map_fn, JS_UNDEFINED, 2, args);
              if (!JS_IsException(rendered)) {
                row.result_handle = rt_impl->retain(rendered);
              } else {
                std::string err = format_js_exception(c);
                if (rt_impl->log_sink) rt_impl->log_sink("error", err);
              }
              JS_FreeValue(c, rendered);
            });

            JS_FreeValue(c, item_fn);
            JS_FreeValue(c, index_fn);
            return row;
          };

          if (est->key_fn_handle != 0) {
            // Keyed reconciliation: reuse rows with matching keys, dispose removed keys
            std::unordered_map<std::string, EachRow> old_by_key;
            old_by_key.reserve(est->rows.size());
            for (auto& r : est->rows) {
              old_by_key.emplace(r.key, std::move(r));
            }
            est->rows.clear();

            std::vector<EachRow> next_rows;
            next_rows.reserve(len);

            rt_impl->graph.batch([&]() {
              JSValueConst key_fn = rt_impl->get_retained(est->key_fn_handle);
              for (uint32_t i = 0; i < len; ++i) {
                JSValue item = JS_GetPropertyUint32(c, list_val, i);
                JSValue idx_val = JS_NewUint32(c, i);
                JSValue kargs[2] = {item, idx_val};
                JSValue kval = JS_UNDEFINED;
                rt_impl->graph.untracked([&]() {
                  kval = JS_Call(c, key_fn, JS_UNDEFINED, 2, kargs);
                });
                std::string key =
                    JS_IsException(kval) ? std::to_string(i) : js_to_std_string(c, kval);
                if (JS_IsException(kval)) {
                  JS_FreeValue(c, JS_GetException(c));
                }
                JS_FreeValue(c, kval);
                JS_FreeValue(c, idx_val);

                if (auto it = old_by_key.find(key); it != old_by_key.end()) {
                  EachRow row = std::move(it->second);
                  old_by_key.erase(it);
                  if (!js_strict_equal(c, rt_impl->get_signal_val(row.item_sig), item)) {
                    rt_impl->set_signal_val(row.item_sig, item);
                    rt_impl->graph.notify_signal(row.item_sig);
                  }
                  JSValue new_idx = JS_NewUint32(c, i);
                  if (!js_strict_equal(c, rt_impl->get_signal_val(row.index_sig), new_idx)) {
                    rt_impl->set_signal_val(row.index_sig, new_idx);
                    rt_impl->graph.notify_signal(row.index_sig);
                  }
                  JS_FreeValue(c, new_idx);
                  next_rows.push_back(std::move(row));
                } else {
                  next_rows.push_back(create_row(std::move(key), item, i));
                }
                JS_FreeValue(c, item);
              }
            });

            // Dispose rows no longer present
            for (auto& [k, row] : old_by_key) {
              rt_impl->dispose_each_row(row);
            }
            est->rows = std::move(next_rows);
          } else {
            // Index-based reconciliation
            while (est->rows.size() > len) {
              auto row = std::move(est->rows.back());
              est->rows.pop_back();
              rt_impl->dispose_each_row(row);
            }
            rt_impl->graph.batch([&]() {
              for (uint32_t i = 0; i < len; ++i) {
                JSValue item = JS_GetPropertyUint32(c, list_val, i);
                if (i < est->rows.size()) {
                  auto& row = est->rows[i];
                  if (!js_strict_equal(c, rt_impl->get_signal_val(row.item_sig), item)) {
                    rt_impl->set_signal_val(row.item_sig, item);
                    rt_impl->graph.notify_signal(row.item_sig);
                  }
                } else {
                  est->rows.push_back(create_row(std::to_string(i), item, i));
                }
                JS_FreeValue(c, item);
              }
            });
          }
          JS_FreeValue(c, list_val);

          JSValue out = JS_NewArray(c);
          for (uint32_t i = 0; i < est->rows.size(); ++i) {
            JSValue v = est->rows[i].result_handle != 0
                            ? JS_DupValue(c, rt_impl->get_retained(est->rows[i].result_handle))
                            : JS_NULL;
            JS_SetPropertyUint32(c, out, i, v);
          }
          return out;
        },
        0,
        0,
        2,
        data);
    JS_FreeValue(ctx, data[0]);
    JS_FreeValue(ctx, data[1]);
    return accessor;
  }

  // ---- Callable host components: View, Text, Scroll, Input, Image ----
  static JSValue js_host_component(JSContext* ctx,
                                   JSValueConst /*this_val*/,
                                   int argc,
                                   JSValueConst* argv,
                                   int magic) {
    auto* self = from_ctx(ctx);
    Tag tag = static_cast<Tag>(magic);
    NodeId id = self->alloc_node_id();
    self->node_tags[id] = tag;
    self->ops.push_back(OpCreateElement{id, tag});

    if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
      JSPropertyEnum* props = nullptr;
      uint32_t count = 0;
      if (JS_GetOwnPropertyNames(
              ctx, &props, &count, argv[0], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
        for (uint32_t i = 0; i < count; ++i) {
          JSPropertyDescriptor desc;
          if (JS_GetOwnProperty(ctx, &desc, argv[0], props[i].atom) > 0) {
            const char* key_c = JS_AtomToCString(ctx, props[i].atom);
            std::string key = key_c ? key_c : "";
            JS_FreeCString(ctx, key_c);

            if ((desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, desc.getter)) {
              if (key == "children") {
                self->insert_dynamic_child(id, desc.getter);
              } else {
                JSValue bind_args[3] = {
                    self->wrap_node(id), JS_NewString(ctx, key.c_str()), desc.getter};
                JSValue r = js_rt_bind_prop(ctx, JS_UNDEFINED, 3, bind_args);
                JS_FreeValue(ctx, r);
                JS_FreeValue(ctx, bind_args[0]);
                JS_FreeValue(ctx, bind_args[1]);
              }
            } else {
              self->apply_prop(id, key, desc.value);
            }
            JS_FreeValue(ctx, desc.value);
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
          }
          JS_FreeAtom(ctx, props[i].atom);
        }
        js_free(ctx, props);
      }
    }
    return self->wrap_node(id);
  }

  static JSValue js_if_component(JSContext* ctx,
                                 JSValueConst /*this_val*/,
                                 int argc,
                                 JSValueConst* argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;
    JSPropertyDescriptor when_desc{};
    JSAtom when_atom = JS_NewAtom(ctx, "when");
    JSValue when_fn = JS_UNDEFINED;
    if (JS_GetOwnProperty(ctx, &when_desc, argv[0], when_atom) > 0) {
      if ((when_desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, when_desc.getter)) {
        when_fn = JS_DupValue(ctx, when_desc.getter);
      } else {
        when_fn = JS_DupValue(ctx, when_desc.value);
      }
      JS_FreeValue(ctx, when_desc.value);
      JS_FreeValue(ctx, when_desc.getter);
      JS_FreeValue(ctx, when_desc.setter);
    }
    JS_FreeAtom(ctx, when_atom);

    JSValue children = JS_GetPropertyStr(ctx, argv[0], "children");
    JSValue else_val = JS_GetPropertyStr(ctx, argv[0], "else");
    JSValue args[3] = {when_fn, children, else_val};
    JSValue res = js_rt_cond(ctx, JS_UNDEFINED, 3, args);
    JS_FreeValue(ctx, when_fn);
    JS_FreeValue(ctx, children);
    JS_FreeValue(ctx, else_val);
    return res;
  }

  static JSValue js_each_component(JSContext* ctx,
                                   JSValueConst /*this_val*/,
                                   int argc,
                                   JSValueConst* argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;
    JSPropertyDescriptor of_desc{};
    JSAtom of_atom = JS_NewAtom(ctx, "of");
    JSValue of_fn = JS_UNDEFINED;
    if (JS_GetOwnProperty(ctx, &of_desc, argv[0], of_atom) > 0) {
      if ((of_desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, of_desc.getter)) {
        of_fn = JS_DupValue(ctx, of_desc.getter);
      } else {
        of_fn = JS_DupValue(ctx, of_desc.value);
      }
      JS_FreeValue(ctx, of_desc.value);
      JS_FreeValue(ctx, of_desc.getter);
      JS_FreeValue(ctx, of_desc.setter);
    }
    JS_FreeAtom(ctx, of_atom);

    JSValue children = JS_GetPropertyStr(ctx, argv[0], "children");
    JSValue key_fn = JS_GetPropertyStr(ctx, argv[0], "key");
    JSValue args[3] = {of_fn, children, key_fn};
    JSValue res = js_rt_each(ctx, JS_UNDEFINED, JS_IsFunction(ctx, key_fn) ? 3 : 2, args);
    JS_FreeValue(ctx, of_fn);
    JS_FreeValue(ctx, children);
    JS_FreeValue(ctx, key_fn);
    return res;
  }

  static JSValue js_window_component(JSContext* ctx,
                                     JSValueConst /*this_val*/,
                                     int argc,
                                     JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;

    JSValue title = JS_GetPropertyStr(ctx, argv[0], "title");
    if (JS_IsString(title)) {
      self->ops.push_back(OpSetWindowTitle{js_to_std_string(ctx, title)});
    }
    JS_FreeValue(ctx, title);

    JSValue children = JS_GetPropertyStr(ctx, argv[0], "children");
    if (JS_IsFunction(ctx, children)) {
      JSValue empty_props = JS_NewObject(ctx);
      JSValue rendered = JS_UNDEFINED;
      self->graph.untracked(
          [&]() { rendered = JS_Call(ctx, children, JS_UNDEFINED, 1, &empty_props); });
      JS_FreeValue(ctx, empty_props);
      JS_FreeValue(ctx, children);
      return rendered;
    }
    return children;
  }

  // ---- Native ES Module initializers ----
  static int init_mod_cppsh(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx, m, "signal", JS_NewCFunction(ctx, &Impl::js_signal, "signal", 1));
    JS_SetModuleExport(ctx, m, "computed", JS_NewCFunction(ctx, &Impl::js_computed, "computed", 1));
    JS_SetModuleExport(ctx, m, "effect", JS_NewCFunction(ctx, &Impl::js_effect, "effect", 1));
    JS_SetModuleExport(ctx, m, "batch", JS_NewCFunction(ctx, &Impl::js_batch, "batch", 1));
    JS_SetModuleExport(
        ctx, m, "untracked", JS_NewCFunction(ctx, &Impl::js_untracked, "untracked", 1));
    JS_SetModuleExport(ctx, m, "cleanup", JS_NewCFunction(ctx, &Impl::js_cleanup, "cleanup", 1));
    JS_SetModuleExport(ctx, m, "mount", JS_NewCFunction(ctx, &Impl::js_mount, "mount", 1));
    JS_SetModuleExport(ctx,
                       m,
                       "View",
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_host_component,
                                            "View",
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(Tag::View)));
    JS_SetModuleExport(ctx,
                       m,
                       "Text",
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_host_component,
                                            "Text",
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(Tag::Text)));
    JS_SetModuleExport(ctx,
                       m,
                       "Scroll",
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_host_component,
                                            "Scroll",
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(Tag::Scroll)));
    JS_SetModuleExport(ctx,
                       m,
                       "Input",
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_host_component,
                                            "Input",
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(Tag::Input)));
    JS_SetModuleExport(ctx,
                       m,
                       "Image",
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_host_component,
                                            "Image",
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(Tag::Image)));
    JS_SetModuleExport(ctx, m, "If", JS_NewCFunction(ctx, &Impl::js_if_component, "If", 1));
    JS_SetModuleExport(ctx, m, "Each", JS_NewCFunction(ctx, &Impl::js_each_component, "Each", 1));
    return 0;
  }

  static int init_mod_rt(JSContext* ctx, JSModuleDef* m) {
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
    return 0;
  }

  static int init_mod_desktop(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(
        ctx, m, "Window", JS_NewCFunction(ctx, &Impl::js_window_component, "Window", 1));
    return 0;
  }

  static JSModuleDef* module_loader(JSContext* ctx, const char* module_name, void* /*opaque*/) {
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
                              "View",
                              "Text",
                              "Scroll",
                              "Input",
                              "Image",
                              "If",
                              "Each"}) {
        JS_AddModuleExport(ctx, m, exp);
      }
      return m;
    }
    if (name == "cppsh:rt" || name == "nsh:rt") {
      JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_rt);
      if (!m) return nullptr;
      for (const char* exp :
           {"element", "text", "append", "insert", "prop", "bindProp", "component", "cond", "each"}) {
        JS_AddModuleExport(ctx, m, exp);
      }
      return m;
    }
    if (name == "cppsh/desktop" || name == "nsh/desktop") {
      JSModuleDef* m = JS_NewCModule(ctx, module_name, &Impl::init_mod_desktop);
      if (!m) return nullptr;
      JS_AddModuleExport(ctx, m, "Window");
      return m;
    }
    JS_ThrowReferenceError(ctx, "unknown native module '%s'", module_name);
    return nullptr;
  }

  Impl() {
    rt = JS_NewRuntime();
    JS_SetRuntimeOpaque(rt, this);
    JS_SetModuleLoaderFunc(rt, nullptr, &Impl::module_loader, this);

    ctx = JS_NewContext(rt);
    JS_SetContextOpaque(ctx, this);

    JS_NewClassID(rt, &node_class_id);
    JSClassDef node_def{};
    node_def.class_name = "CppshNode";
    node_def.finalizer = &Impl::node_finalizer;
    JS_NewClass(rt, node_class_id, &node_def);

    JS_NewClassID(rt, &gc_root_class_id);
    JSClassDef gc_def{};
    gc_def.class_name = "CppshGcRoot";
    gc_def.gc_mark = &Impl::gc_root_mark;
    JS_NewClass(rt, gc_root_class_id, &gc_def);

    JSValue global = JS_GetGlobalObject(ctx);
    gc_root = JS_NewObjectClass(ctx, static_cast<int>(gc_root_class_id));
    JS_DefinePropertyValueStr(ctx, global, kGcRootProp, JS_DupValue(ctx, gc_root), 0);

    JS_DefinePropertyValueStr(
        ctx, global, "If", JS_NewCFunction(ctx, &Impl::js_if_component, "If", 1), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx, global, "Each", JS_NewCFunction(ctx, &Impl::js_each_component, "Each", 1), JS_PROP_C_W_E);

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

    JS_FreeValue(ctx, global);
  }

  ~Impl() {
    if (mount_owner.has_value()) {
      graph.dispose_owner(*mount_owner);
      mount_owner.reset();
    }
    each_states.clear();
    cond_states.clear();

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

    JSValue global = JS_GetGlobalObject(ctx);
    JSAtom root_atom = JS_NewAtom(ctx, kGcRootProp);
    JS_DeleteProperty(ctx, global, root_atom, 0);
    JS_FreeAtom(ctx, root_atom);
    JS_FreeValue(ctx, global);
    JS_FreeValue(ctx, gc_root);
    gc_root = JS_UNDEFINED;

    JS_SetRuntimeOpaque(rt, nullptr);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
  }
};

JsRuntime::JsRuntime() : impl_(std::make_unique<Impl>()) {}
JsRuntime::~JsRuntime() = default;

void JsRuntime::set_base_dir(std::string dir) {
  impl_->base_dir = std::move(dir);
}

JsEvalResult JsRuntime::eval_module(std::string_view source, std::string_view filename) {
  std::string fname(filename);
  if (impl_->base_dir.empty()) {
    std::filesystem::path p(fname);
    if (p.has_parent_path()) {
      impl_->base_dir = p.parent_path().string();
    }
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

JsEvalResult JsRuntime::dispatch_press(NodeId node_id) {
  auto it = impl_->press_handlers.find(node_id);
  if (it == impl_->press_handlers.end()) {
    return JsEvalResult{true, {}};
  }
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) {
    return JsEvalResult{true, {}};
  }

  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 0, nullptr); });
  if (JS_IsException(res)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_change_text(NodeId node_id, std::string_view text) {
  auto it = impl_->change_text_handlers.find(node_id);
  if (it == impl_->change_text_handlers.end()) {
    return JsEvalResult{true, {}};
  }
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) {
    return JsEvalResult{true, {}};
  }

  JSValue arg = JS_NewStringLen(impl_->ctx, text.data(), text.size());
  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &arg); });
  JS_FreeValue(impl_->ctx, arg);
  if (JS_IsException(res)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_submit(NodeId node_id, std::string_view text) {
  auto it = impl_->submit_handlers.find(node_id);
  if (it == impl_->submit_handlers.end()) {
    return JsEvalResult{true, {}};
  }
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) {
    return JsEvalResult{true, {}};
  }

  JSValue arg = JS_NewStringLen(impl_->ctx, text.data(), text.size());
  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &arg); });
  JS_FreeValue(impl_->ctx, arg);
  if (JS_IsException(res)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }
  JS_FreeValue(impl_->ctx, res);
  return drain_jobs();
}

JsEvalResult JsRuntime::dispatch_scroll(NodeId node_id, Point offset) {
  auto it = impl_->scroll_handlers.find(node_id);
  if (it == impl_->scroll_handlers.end()) {
    return JsEvalResult{true, {}};
  }
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) {
    return JsEvalResult{true, {}};
  }

  JSValue ev = JS_NewObject(impl_->ctx);
  JS_DefinePropertyValueStr(impl_->ctx, ev, "x", JS_NewFloat64(impl_->ctx, offset.x), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(impl_->ctx, ev, "y", JS_NewFloat64(impl_->ctx, offset.y), JS_PROP_C_W_E);

  JSValue res = JS_UNDEFINED;
  impl_->graph.batch([&]() { res = JS_Call(impl_->ctx, fn, JS_UNDEFINED, 1, &ev); });
  JS_FreeValue(impl_->ctx, ev);
  if (JS_IsException(res)) {
    return JsEvalResult{false, format_js_exception(impl_->ctx)};
  }
  JS_FreeValue(impl_->ctx, res);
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
  return out;
}

void JsRuntime::set_log_sink(LogSink sink) {
  impl_->log_sink = std::move(sink);
}

uint32_t JsRuntime::allocated_node_count() const noexcept {
  return impl_->next_node_id - (kRootNodeId + 1);
}

}  // namespace cppsh
