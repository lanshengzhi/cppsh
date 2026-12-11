#include "cppsh/js/runtime.hpp"

#include "atoms.hpp"
#include "protocol.hpp"

#include <quickjs.h>

#include <algorithm>
#include <cmath>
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

inline bool js_strict_equal(JSContext* ctx, JSValueConst a, JSValueConst b) {
  return JS_IsStrictEqual(ctx, a, b);
}

inline bool parse_tag(std::string_view tag_name, Tag& out) noexcept {
  if (tag_name == "view") {
    out = Tag::View;
    return true;
  }
  if (tag_name == "text") {
    out = Tag::Text;
    return true;
  }
  if (tag_name == "scroll") {
    out = Tag::Scroll;
    return true;
  }
  if (tag_name == "input") {
    out = Tag::Input;
    return true;
  }
  if (tag_name == "image") {
    out = Tag::Image;
    return true;
  }
  if (tag_name == "overlay") {
    out = Tag::Overlay;
    return true;
  }
  if (tag_name == "window") {
    out = Tag::Window;
    return true;
  }
  if (tag_name == "native") {
    out = Tag::Native;
    return true;
  }
  return false;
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
    std::optional<OwnerId> parent_owner;
    std::vector<EachRow> rows;
    bool disposed = false;
  };

  struct CondState {
    uint32_t when_accessor_handle = 0;
    uint32_t then_handle = 0;
    uint32_t else_handle = 0;
    std::optional<OwnerId> parent_owner;
    bool initialized = false;
    bool last_truthy = false;
    OwnerId branch_owner{};
    uint32_t result_handle = 0;
    bool disposed = false;
  };

  struct ListSlot {
    int64_t bound_index = -1;
    NodeId root_node_id = kInvalidNodeId;
    EachRow row;
  };

  struct ListState {
    NodeId scroll_id = kInvalidNodeId;
    NodeId spacer_id = kInvalidNodeId;
    uint32_t data_accessor_handle = 0;
    uint32_t render_fn_handle = 0;
    std::optional<OwnerId> parent_owner;
    float item_height = 48.0f;
    int overscan = 4;
    SignalId scroll_y_sig{};
    SignalId viewport_h_sig{};
    std::vector<ListSlot> pool;
    uint32_t last_start = UINT32_MAX;
    uint32_t last_end = UINT32_MAX;
    uint32_t last_total = UINT32_MAX;
    uint32_t last_data_handle = 0;
    bool disposed = false;
  };

  struct ErrorBoundaryState {
    uint32_t fallback_handle = 0;
    uint32_t children_handle = 0;
    std::optional<OwnerId> parent_owner;
    SignalId error_sig{};
    OwnerId branch_owner{};
    uint32_t result_handle = 0;
    bool disposed = false;
  };

  struct TimerEntry {
    uint32_t fn_handle = 0;
    bool repeat = false;
  };

  struct PendingPromise {
    uint32_t resolve_handle = 0;
    uint32_t reject_handle = 0;
  };

  JSRuntime* rt = nullptr;
  JSContext* ctx = nullptr;
  JSClassID node_class_id = 0;
  JSClassID gc_root_class_id = 0;
  JSValue gc_root = JS_UNDEFINED;
  detail::AtomTable atoms;

  std::shared_ptr<const NativeRegistry> registry;
  JsHostServices services;
  std::string base_dir;
  ReactiveGraph graph;
  std::optional<OwnerId> mount_owner;

  std::vector<JSValue> signal_values;
  std::vector<JSValue> retained;
  std::vector<uint32_t> free_retained;

  // Node IDs with turn-deferred free-list recycling (prevents same-turn ID collision)
  NodeId next_node_id = kRootNodeId + 1;
  std::vector<NodeId> free_node_ids;
  std::vector<NodeId> pending_free_node_ids;
  uint32_t total_allocated_nodes = 0;

  bool has_primary_window = false;
  std::unordered_map<NodeId, EventMask> event_masks;
  std::unordered_map<NodeId, uint32_t> press_handlers;
  std::unordered_map<NodeId, uint32_t> change_text_handlers;
  std::unordered_map<NodeId, uint32_t> submit_handlers;
  std::unordered_map<NodeId, uint32_t> scroll_handlers;
  std::unordered_map<NodeId, uint32_t> dismiss_handlers;
  std::unordered_map<NodeId, uint32_t> close_handlers;
  std::unordered_map<NodeId, uint32_t> native_event_handlers;
  std::unordered_map<NodeId, uint32_t> key_down_handlers;
  std::unordered_map<NodeId, uint32_t> hover_in_handlers;
  std::unordered_map<NodeId, uint32_t> hover_out_handlers;
  std::unordered_map<NodeId, uint32_t> focus_handlers;
  std::unordered_map<NodeId, uint32_t> blur_handlers;

  std::unordered_map<NodeId, ScrollConfig> scroll_configs;
  std::unordered_map<NodeId, InputProps> input_props;
  std::unordered_map<NodeId, ImageProps> image_props;
  std::unordered_map<NodeId, OverlayProps> overlay_props;
  std::unordered_map<NodeId, WindowProps> window_props;
  std::unordered_map<NodeId, NativeProps> native_props;

  std::unordered_map<NodeId, ParentChildren> parent_children;
  // Dense node tag table (0xFF = not alive/not element) -> O(1) array access instead of hash map!
  static constexpr uint8_t kDeadTag = 0xFF;
  std::vector<uint8_t> node_tags;
  // Tracks static template cloned node blocks for O(1) clone (no per-child parent_children allocs)
  struct ClonedBlock {
    NodeId base_id = kInvalidNodeId;
    uint32_t count = 0;
    std::vector<NodeId> ids;
  };
  std::unordered_map<NodeId, ClonedBlock> cloned_blocks;

  inline void set_node_tag(NodeId id, Tag tag) {
    if (id >= node_tags.size()) {
      node_tags.resize(static_cast<size_t>(id) + 1, kDeadTag);
    }
    node_tags[id] = static_cast<uint8_t>(tag);
  }
  inline bool has_node_tag(NodeId id) const noexcept {
    return id < node_tags.size() && node_tags[id] != kDeadTag;
  }
  inline Tag get_node_tag(NodeId id) const noexcept {
    return has_node_tag(id) ? static_cast<Tag>(node_tags[id]) : Tag::View;
  }
  inline void clear_node_tag(NodeId id) noexcept {
    if (id < node_tags.size()) node_tags[id] = kDeadTag;
  }

  // Handle-keyed control-flow states (erased on owner cleanup -> zero leak!)
  uint32_t next_state_id = 1;
  std::unordered_map<uint32_t, std::unique_ptr<EachState>> each_states;
  std::unordered_map<uint32_t, std::unique_ptr<CondState>> cond_states;
  std::unordered_map<uint32_t, std::unique_ptr<ListState>> list_states;
  std::unordered_map<uint32_t, std::unique_ptr<ErrorBoundaryState>> error_boundaries;

  // Static subtree templates
  std::vector<std::shared_ptr<const TemplateDef>> templates;

  // Context IDs & default value handles
  uint32_t next_context_id = 1;
  std::unordered_map<uint32_t, uint32_t> context_defaults;

  // Environment signals (P3)
  EnvState current_env{};
  SignalId env_window_size_sig{};
  SignalId env_color_scheme_sig{};
  SignalId env_scale_factor_sig{};

  // In-memory Storage fallback when host doesn't supply StorageBackend
  std::unordered_map<std::string, std::string> fallback_storage;

  // Native animation IDs
  AnimId next_anim_id = 1;

  // Timers & pending Promises
  uint32_t next_timer_id = 1;
  std::unordered_map<uint32_t, TimerEntry> timers;
  uint64_t next_promise_id = 1;
  std::unordered_map<uint64_t, PendingPromise> pending_promises;

  std::unordered_map<JSModuleDef*, const NativeModuleSpec*> module_specs;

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

  void report_error(const std::string& err) {
    if (graph.dispatch_error(err)) return;
    if (log_sink) {
      log_sink("error", err);
    } else {
      std::fprintf(stderr, "[cppsh-js] error: %s\n", err.c_str());
    }
  }

  JSValue create_tracked_promise(uint64_t& out_promise_id) {
    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) {
      out_promise_id = 0;
      return promise;
    }
    out_promise_id = next_promise_id++;
    pending_promises[out_promise_id] = PendingPromise{retain(resolving[0]), retain(resolving[1])};
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    return promise;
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

  // ---- Node helpers with ID recycling ----
  NodeId alloc_node_id() noexcept {
    ++total_allocated_nodes;
    if (!free_node_ids.empty()) {
      NodeId id = free_node_ids.back();
      free_node_ids.pop_back();
      return id;
    }
    return next_node_id++;
  }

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

  void destroy_js_value_nodes(JSValueConst val) {
    if (JS_IsNull(val) || JS_IsUndefined(val) || JS_IsBool(val)) return;
    if (NodeId nid = unwrap_node(val); nid != kInvalidNodeId) {
      destroy_node_subtree(nid);
      return;
    }
    if (JS_IsArray(val)) {
      JSValue lv = JS_GetProperty(ctx, val, atoms.length);
      uint32_t len = 0;
      JS_ToUint32(ctx, &len, lv);
      JS_FreeValue(ctx, lv);
      for (uint32_t i = 0; i < len; ++i) {
        JSValue item = JS_GetPropertyUint32(ctx, val, i);
        destroy_js_value_nodes(item);
        JS_FreeValue(ctx, item);
      }
    }
  }

  void destroy_node_subtree(NodeId id) {
    if (id == kInvalidNodeId || id == kRootNodeId) return;
    release_handler(press_handlers, id);
    release_handler(change_text_handlers, id);
    release_handler(submit_handlers, id);
    release_handler(scroll_handlers, id);
    release_handler(dismiss_handlers, id);
    release_handler(close_handlers, id);
    release_handler(native_event_handlers, id);
    release_handler(key_down_handlers, id);
    release_handler(hover_in_handlers, id);
    release_handler(hover_out_handlers, id);
    release_handler(focus_handlers, id);
    release_handler(blur_handlers, id);
    event_masks.erase(id);
    scroll_configs.erase(id);
    input_props.erase(id);
    image_props.erase(id);
    overlay_props.erase(id);
    window_props.erase(id);
    native_props.erase(id);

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
          if (entry.dynamic_text_node != kInvalidNodeId &&
              std::find(entry.dynamic_nodes.begin(),
                        entry.dynamic_nodes.end(),
                        entry.dynamic_text_node) == entry.dynamic_nodes.end()) {
            destroy_node_subtree(entry.dynamic_text_node);
          }
        }
      }
    }
    if (auto bit = cloned_blocks.find(id); bit != cloned_blocks.end()) {
      ClonedBlock blk = std::move(bit->second);
      cloned_blocks.erase(bit);
      if (blk.ids.empty()) {
        for (uint32_t i = 1; i < blk.count; ++i) {
          NodeId cid = blk.base_id + i;
          clear_node_tag(cid);
          ops.push_back(OpDestroyNode{cid});
          pending_free_node_ids.push_back(cid);
        }
      } else {
        for (size_t i = 1; i < blk.ids.size(); ++i) {
          NodeId cid = blk.ids[i];
          clear_node_tag(cid);
          ops.push_back(OpDestroyNode{cid});
          pending_free_node_ids.push_back(cid);
        }
      }
    }
    clear_node_tag(id);
    ops.push_back(OpAnimation{AnimOpUnbindNode{id}});
    ops.push_back(OpDestroyNode{id});
    pending_free_node_ids.push_back(id);
  }

  void free_signal(SignalId id) {
    if (id.valid() && id.index < signal_values.size()) {
      JS_FreeValue(ctx, signal_values[id.index]);
      signal_values[id.index] = JS_UNDEFINED;
    }
    graph.dispose_signal(id);
  }

  void dispose_each_row(EachRow& row) {
    if (row.result_handle != 0) {
      destroy_js_value_nodes(get_retained(row.result_handle));
    }
    if (row.owner.valid()) graph.dispose_owner(row.owner);
    free_signal(row.item_sig);
    free_signal(row.index_sig);
    release(row.item_fn_handle);
    release(row.index_fn_handle);
    release(row.result_handle);
  }

  void set_signal_val(SignalId id, JSValueConst val) {
    if (id.index >= signal_values.size()) {
      signal_values.resize(static_cast<size_t>(id.index) + 1, JS_UNDEFINED);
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

  JSValue make_readonly_signal_js(SignalId id) {
    JSValue id_data[2] = {JS_NewUint32(ctx, id.index), JS_NewUint32(ctx, id.generation)};
    JSValue getter = JS_NewCFunctionData(ctx, &Impl::js_signal_get, 0, 0, 2, id_data);
    JS_FreeValue(ctx, id_data[0]);
    JS_FreeValue(ctx, id_data[1]);
    return getter;
  }

  void sync_env_signals(const EnvState& env) {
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
      JSValue len_val = JS_GetProperty(ctx, val, atoms.length);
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
      } else {
        report_error(format_js_exception(ctx));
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
        report_error(format_js_exception(ctx));
        JS_FreeValue(ctx, val);
        return;
      }

      while (JS_IsFunction(ctx, val)) {
        JSValue next = JS_Call(ctx, val, JS_UNDEFINED, 0, nullptr);
        JS_FreeValue(ctx, val);
        if (JS_IsException(next)) {
          report_error(format_js_exception(ctx));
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
    if (id != kRootNodeId && !has_node_tag(id)) return;

    if (key == "style") {
      std::vector<detail::DecodedAnimBinding> anim_bindings;
      Style style = detail::decode_style_value(ctx, val, atoms, &anim_bindings);
      ops.push_back(OpSetStyle{id, std::move(style)});
      for (const auto& ab : anim_bindings) {
        ops.push_back(OpAnimation{AnimOpBind{ab.anim_id, id, ab.prop, ab.range}});
      }
      return;
    }

    if (key == "ref") {
      JSValue node_js = wrap_node(id);
      if (JS_IsFunction(ctx, val)) {
        // Support signal ref (has .set) or callback ref(el)
        JSValue set_fn = JS_GetPropertyStr(ctx, val, "set");
        if (JS_IsFunction(ctx, set_fn)) {
          JSValue r = JS_Call(ctx, set_fn, val, 1, &node_js);
          JS_FreeValue(ctx, r);
        } else {
          JSValue r = JS_Call(ctx, val, JS_UNDEFINED, 1, &node_js);
          JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, set_fn);
      }
      JS_FreeValue(ctx, node_js);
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
    if (key == "onDismiss") {
      set_event_handler(dismiss_handlers, id, EventMask::kDismiss, val);
      return;
    }
    if (key == "onClose") {
      set_event_handler(close_handlers, id, EventMask::kClose, val);
      return;
    }
    if (key == "onNativeEvent") {
      set_event_handler(native_event_handlers, id, EventMask::kNativeEvent, val);
      return;
    }
    if (key == "onKeyDown") {
      set_event_handler(key_down_handlers, id, EventMask::kKeyDown, val);
      return;
    }
    if (key == "onHoverIn") {
      set_event_handler(hover_in_handlers, id, EventMask::kHoverIn, val);
      return;
    }
    if (key == "onHoverOut") {
      set_event_handler(hover_out_handlers, id, EventMask::kHoverOut, val);
      return;
    }
    if (key == "onFocus") {
      set_event_handler(focus_handlers, id, EventMask::kFocus, val);
      return;
    }
    if (key == "onBlur") {
      set_event_handler(blur_handlers, id, EventMask::kBlur, val);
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

    Tag tag = get_node_tag(id);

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
      if (changed) ops.push_back(OpSetInputProps{id, ip});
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
          JSValue uri = JS_GetProperty(ctx, val, atoms.uri);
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
      if (changed) ops.push_back(OpSetImageProps{id, img});
      return;
    }

    if (tag == Tag::Overlay) {
      auto& ov = overlay_props[id];
      bool changed = false;
      if (key == "modal") {
        ov.modal = JS_ToBool(ctx, val) > 0;
        changed = true;
      } else if (key == "dismissOnOutsidePress") {
        ov.dismiss_on_outside_press = JS_ToBool(ctx, val) > 0;
        changed = true;
      } else if (key == "backdropColor" && JS_IsString(val)) {
        if (auto c = Color::parse(js_to_std_string(ctx, val))) {
          ov.backdrop_color = *c;
          changed = true;
        }
      }
      if (changed) ops.push_back(OpSetOverlayProps{id, ov});
      return;
    }

    if (tag == Tag::Window) {
      auto& wp = window_props[id];
      bool changed = false;
      if (key == "id" && JS_IsString(val)) {
        wp.id = js_to_std_string(ctx, val);
        changed = true;
      } else if (key == "title" && JS_IsString(val)) {
        wp.title = js_to_std_string(ctx, val);
        changed = true;
        if (wp.is_primary) {
          ops.push_back(OpSetWindowTitle{wp.title});
        }
      } else if (key == "width" && JS_IsNumber(val)) {
        double w = 0;
        JS_ToFloat64(ctx, &w, val);
        wp.width = static_cast<float>(w);
        changed = true;
      } else if (key == "height" && JS_IsNumber(val)) {
        double h = 0;
        JS_ToFloat64(ctx, &h, val);
        wp.height = static_cast<float>(h);
        changed = true;
      }
      if (changed) ops.push_back(OpSetWindowProps{id, wp});
      return;
    }

    if (tag == Tag::Native) {
      auto& np = native_props[id];
      bool changed = false;
      if (key == "component" && JS_IsString(val)) {
        np.component = js_to_std_string(ctx, val);
        changed = true;
      } else if (key == "props" && JS_IsObject(val) && !JS_IsNull(val)) {
        NativeValue nv = detail::js_to_native_value(ctx, val);
        if (nv.is_object()) {
          np.props = nv.as_object();
          changed = true;
        }
      }
      if (changed) ops.push_back(OpSetNativeProps{id, np});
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

  // ---- Global console / timers / fetch / Clipboard / Storage ----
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

  static JSValue js_set_timer(JSContext* ctx,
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

  static JSValue js_clear_timer(JSContext* ctx,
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

  static JSValue js_fetch(JSContext* ctx, JSValueConst /*this_val*/, int argc, JSValueConst* argv) {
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

  static JSValue js_clipboard_write(JSContext* ctx,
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

  static JSValue js_clipboard_read(JSContext* ctx,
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

  // ---- Storage API (P3) ----
  static JSValue js_storage_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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

  static JSValue js_storage_set(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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

  static JSValue js_storage_remove(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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

  static JSValue js_storage_clear(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    auto* self = from_ctx(ctx);
    if (self->services.storage.clear) {
      self->services.storage.clear();
    } else {
      self->fallback_storage.clear();
    }
    return JS_UNDEFINED;
  }

  static JSValue js_storage_keys(JSContext* ctx, JSValueConst, int, JSValueConst*) {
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

  void settle_promise_internal(uint64_t promise_id, const NativeAsyncResult& result) {
    auto it = pending_promises.find(promise_id);
    if (it == pending_promises.end()) return;
    uint32_t res_h = it->second.resolve_handle;
    uint32_t rej_h = it->second.reject_handle;
    pending_promises.erase(it);

    if (result.ok) {
      JSValue v = detail::native_value_to_js(ctx, result.value);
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
        self->report_error(format_js_exception(self->ctx));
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
          self->report_error(format_js_exception(self->ctx));
        }
        JS_FreeValue(self->ctx, res);
      }
      self->release(fn_handle);
    });
    return JS_UNDEFINED;
  }

  // ---- P3: Context API (`context(defaultValue)` -> callable reader with `.Provider`) ----
  static JSValue js_context_read(JSContext* ctx,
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

  static JSValue js_context_provider(JSContext* ctx,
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

  static JSValue js_create_context(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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
  static JSValue js_error_boundary(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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
    size_t len = 0;
    const char* raw = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!raw) return JS_ThrowTypeError(ctx, "element expects a string tag name");
    Tag tag = Tag::View;
    bool ok = parse_tag(std::string_view(raw, len), tag);
    if (!ok) {
      std::string bad(raw, len);
      JS_FreeCString(ctx, raw);
      return JS_ThrowTypeError(ctx, "unknown host element tag: %s", bad.c_str());
    }
    JS_FreeCString(ctx, raw);

    NodeId id = self->alloc_node_id();
    self->set_node_tag(id, tag);
    self->ops.push_back(OpCreateElement{id, tag});
    if (tag == Tag::Window) {
      auto& wp = self->window_props[id];
      wp.is_primary = !self->has_primary_window;
      self->has_primary_window = true;
      self->ops.push_back(OpSetWindowProps{id, wp});
    }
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

  // Pre-decode static subtree blueprint `[tag, styleOrNull, ...children]` once into TemplateDef.
  bool compile_template_node(JSValueConst spec, int32_t parent_idx, TemplateDef& out) {
    if (JS_IsString(spec) || JS_IsNumber(spec)) {
      TemplateNodeDef def;
      def.is_text_fragment = true;
      def.text = js_to_std_string(ctx, spec);
      def.parent_index = parent_idx;
      out.nodes.push_back(std::move(def));
      return true;
    }
    if (!JS_IsArray(spec)) return false;

    JSValue lv = JS_GetProperty(ctx, spec, atoms.length);
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    if (len < 1) return false;

    JSValue tag_v = JS_GetPropertyUint32(ctx, spec, 0);
    size_t tlen = 0;
    const char* tstr = JS_ToCStringLen(ctx, &tlen, tag_v);
    Tag tag = Tag::View;
    bool ok = tstr && parse_tag(std::string_view(tstr, tlen), tag);
    if (tstr) JS_FreeCString(ctx, tstr);
    JS_FreeValue(ctx, tag_v);
    if (!ok) return false;

    int32_t my_idx = static_cast<int32_t>(out.nodes.size());
    TemplateNodeDef def;
    def.is_text_fragment = false;
    def.tag = tag;
    def.parent_index = parent_idx;

    if (len >= 2) {
      JSValue style_v = JS_GetPropertyUint32(ctx, spec, 1);
      if (JS_IsObject(style_v) && !JS_IsNull(style_v)) {
        def.style = detail::decode_style_value(ctx, style_v, atoms, nullptr);
        def.has_style = true;
      }
      JS_FreeValue(ctx, style_v);
    }
    out.nodes.push_back(std::move(def));

    for (uint32_t i = 2; i < len; ++i) {
      JSValue child = JS_GetPropertyUint32(ctx, spec, i);
      compile_template_node(child, my_idx, out);
      JS_FreeValue(ctx, child);
    }
    return true;
  }

  static JSValue js_rt_template(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 1) return JS_ThrowTypeError(ctx, "template expects a descriptor array");
    auto def = std::make_shared<TemplateDef>();
    if (!self->compile_template_node(argv[0], -1, *def) || def->nodes.empty()) {
      return JS_ThrowTypeError(ctx, "invalid template descriptor");
    }
    uint32_t handle = static_cast<uint32_t>(self->templates.size());
    self->templates.push_back(std::move(def));
    return JS_NewUint32(ctx, handle);
  }

  static JSValue js_rt_clone(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    uint32_t handle = 0;
    if (argc < 1 || JS_ToUint32(ctx, &handle, argv[0]) != 0 || handle >= self->templates.size()) {
      return JS_ThrowTypeError(ctx, "clone: invalid template handle");
    }
    const auto& tmpl = self->templates[handle];
    size_t n = tmpl->nodes.size();

    OpCreateTemplate op;
    op.tmpl = tmpl;

    NodeId root_id = kInvalidNodeId;
    if (self->free_node_ids.empty()) {
      // Zero-alloc contiguous fast path!
      op.base_id = self->next_node_id;
      self->next_node_id += static_cast<NodeId>(n);
      self->total_allocated_nodes += static_cast<uint32_t>(n);
      root_id = op.base_id;
      if (op.base_id + n > self->node_tags.size()) {
        self->node_tags.resize(op.base_id + n, kDeadTag);
      }
      for (size_t i = 0; i < n; ++i) {
        const auto& def = tmpl->nodes[i];
        if (!def.is_text_fragment) {
          self->node_tags[op.base_id + i] = static_cast<uint8_t>(def.tag);
        }
      }
      if (n > 1) {
        self->cloned_blocks.emplace(root_id, ClonedBlock{op.base_id, static_cast<uint32_t>(n), {}});
      }
    } else {
      op.ids.reserve(n);
      for (size_t i = 0; i < n; ++i) {
        NodeId nid = self->alloc_node_id();
        op.ids.push_back(nid);
      }
      root_id = op.ids[0];
      for (size_t i = 0; i < n; ++i) {
        const auto& def = tmpl->nodes[i];
        if (!def.is_text_fragment) self->set_node_tag(op.ids[i], def.tag);
      }
      if (n > 1) {
        self->cloned_blocks.emplace(root_id, ClonedBlock{kInvalidNodeId, 0, op.ids});
      }
    }

    self->ops.push_back(std::move(op));
    return self->wrap_node(root_id);
  }

  static JSValue js_rt_spread(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 2) return JS_UNDEFINED;
    NodeId id = self->unwrap_node(argv[0]);
    if (id == kInvalidNodeId) return JS_ThrowTypeError(ctx, "spread: invalid node");

    auto apply_obj = [self, ctx, id](JSValueConst obj) {
      if (!JS_IsObject(obj) || JS_IsNull(obj)) return;
      JSPropertyEnum* props = nullptr;
      uint32_t count = 0;
      if (JS_GetOwnPropertyNames(ctx, &props, &count, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) ==
          0) {
        for (uint32_t i = 0; i < count; ++i) {
          const char* k = JS_AtomToCString(ctx, props[i].atom);
          JSValue v = JS_GetProperty(ctx, obj, props[i].atom);
          if (k) {
            self->apply_prop(id, k, v);
          }
          JS_FreeCString(ctx, k);
          JS_FreeValue(ctx, v);
          JS_FreeAtom(ctx, props[i].atom);
        }
        js_free(ctx, props);
      }
    };

    if (JS_IsFunction(ctx, argv[1])) {
      uint32_t fn_handle = self->retain(argv[1]);
      self->graph.on_cleanup([self, fn_handle]() mutable { self->release(fn_handle); });
      self->graph.create_effect([self, ctx, id, fn_handle, apply_obj]() {
        if (!self->has_node_tag(id)) return;
        JSValueConst fn = self->get_retained(fn_handle);
        JSValue obj = JS_Call(ctx, fn, JS_UNDEFINED, 0, nullptr);
        if (JS_IsException(obj)) {
          self->report_error(format_js_exception(ctx));
        } else {
          apply_obj(obj);
        }
        JS_FreeValue(ctx, obj);
      });
    } else {
      apply_obj(argv[1]);
    }
    return JS_UNDEFINED;
  }

  static JSValue js_rt_merge(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JSValue out = JS_NewObject(ctx);
    for (int a = 0; a < argc; ++a) {
      if (!JS_IsObject(argv[a]) || JS_IsNull(argv[a])) continue;
      JSPropertyEnum* props = nullptr;
      uint32_t count = 0;
      if (JS_GetOwnPropertyNames(
              ctx, &props, &count, argv[a], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
        for (uint32_t i = 0; i < count; ++i) {
          JSPropertyDescriptor desc{};
          if (JS_GetOwnProperty(ctx, &desc, argv[a], props[i].atom) > 0) {
            if (desc.flags & JS_PROP_GETSET) {
              JS_DefineProperty(ctx,
                                out,
                                props[i].atom,
                                JS_UNDEFINED,
                                desc.getter,
                                desc.setter,
                                JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE | JS_PROP_HAS_GET |
                                    JS_PROP_HAS_SET | JS_PROP_HAS_CONFIGURABLE |
                                    JS_PROP_HAS_ENUMERABLE);
            } else {
              JS_DefinePropertyValue(ctx, out, props[i].atom, JS_DupValue(ctx, desc.value),
                                     JS_PROP_C_W_E);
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
    return out;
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
    size_t len = 0;
    const char* key = JS_ToCStringLen(ctx, &len, argv[1]);
    if (key) {
      self->apply_prop(id, std::string_view(key, len), argv[2]);
      JS_FreeCString(ctx, key);
    }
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
      if (!self->has_node_tag(id)) return;
      JSValueConst fn = self->get_retained(fn_handle);
      JSValue val = JS_Call(self->ctx, fn, JS_UNDEFINED, 0, nullptr);
      if (JS_IsException(val)) {
        self->report_error(format_js_exception(self->ctx));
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
    JSValue props =
        (argc >= 2 && !JS_IsUndefined(argv[1])) ? JS_DupValue(ctx, argv[1]) : JS_NewObject(ctx);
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

    uint32_t sid = self->next_state_id++;
    auto state = std::make_unique<CondState>();
    CondState* st = state.get();
    st->when_accessor_handle = self->retain(argv[0]);
    st->then_handle = self->retain(argv[1]);
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
      st->else_handle = self->retain(argv[2]);
    }
    st->parent_owner = self->graph.current_owner();
    self->cond_states[sid] = std::move(state);

    self->graph.on_cleanup([self, sid]() {
      auto it = self->cond_states.find(sid);
      if (it == self->cond_states.end()) return;
      auto st_ptr = std::move(it->second);
      self->cond_states.erase(it);
      st_ptr->disposed = true;
      if (st_ptr->branch_owner.valid()) {
        self->graph.dispose_owner(st_ptr->branch_owner);
        st_ptr->branch_owner = OwnerId{};
      }
      if (st_ptr->result_handle != 0) {
        self->destroy_js_value_nodes(self->get_retained(st_ptr->result_handle));
        self->release(st_ptr->result_handle);
      }
      self->release(st_ptr->when_accessor_handle);
      self->release(st_ptr->then_handle);
      self->release(st_ptr->else_handle);
    });

    JSValue data = JS_NewUint32(ctx, sid);
    JSValue accessor = JS_NewCFunctionData(
        ctx,
        [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
          auto* rt_impl = from_ctx(c);
          uint32_t id = 0;
          JS_ToUint32(c, &id, d[0]);
          auto it = rt_impl->cond_states.find(id);
          if (it == rt_impl->cond_states.end() || it->second->disposed) return JS_NULL;
          CondState* cst = it->second.get();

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
              rt_impl->destroy_js_value_nodes(rt_impl->get_retained(cst->result_handle));
              rt_impl->release(cst->result_handle);
            }

            uint32_t branch_h = truthy ? cst->then_handle : cst->else_handle;
            if (branch_h != 0) {
              cst->branch_owner = rt_impl->graph.create_child_owner(std::nullopt, cst->parent_owner);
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
                } else {
                  rt_impl->report_error(format_js_exception(c));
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
        1,
        &data);
    JS_FreeValue(ctx, data);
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
    uint32_t sid = self->next_state_id++;
    auto state = std::make_unique<EachState>();
    EachState* st = state.get();
    st->list_accessor_handle = self->retain(argv[0]);
    st->map_fn_handle = self->retain(argv[1]);
    if (argc >= 3 && JS_IsFunction(ctx, argv[2])) {
      st->key_fn_handle = self->retain(argv[2]);
    }
    st->parent_owner = self->graph.current_owner();
    self->each_states[sid] = std::move(state);

    self->graph.on_cleanup([self, sid]() {
      auto it = self->each_states.find(sid);
      if (it == self->each_states.end()) return;
      auto st_ptr = std::move(it->second);
      self->each_states.erase(it);
      st_ptr->disposed = true;
      for (auto& row : st_ptr->rows) {
        self->dispose_each_row(row);
      }
      st_ptr->rows.clear();
      self->release(st_ptr->list_accessor_handle);
      self->release(st_ptr->map_fn_handle);
      self->release(st_ptr->key_fn_handle);
    });

    JSValue data = JS_NewUint32(ctx, sid);
    JSValue accessor = JS_NewCFunctionData(
        ctx,
        [](JSContext* c, JSValueConst, int, JSValueConst*, int, JSValue* d) -> JSValue {
          auto* rt_impl = from_ctx(c);
          uint32_t id = 0;
          JS_ToUint32(c, &id, d[0]);
          auto it = rt_impl->each_states.find(id);
          if (it == rt_impl->each_states.end() || it->second->disposed) return JS_NewArray(c);
          EachState* est = it->second.get();

          JSValueConst list_acc = rt_impl->get_retained(est->list_accessor_handle);
          JSValue list_val = JS_IsFunction(c, list_acc)
                                 ? JS_Call(c, list_acc, JS_UNDEFINED, 0, nullptr)
                                 : JS_DupValue(c, list_acc);
          if (JS_IsException(list_val)) return list_val;

          uint32_t len = 0;
          if (JS_IsArray(list_val)) {
            JSValue lv = JS_GetProperty(c, list_val, rt_impl->atoms.length);
            JS_ToUint32(c, &len, lv);
            JS_FreeValue(c, lv);
          }

          auto create_row = [&](std::string key, JSValueConst item, uint32_t idx) -> EachRow {
            EachRow row;
            row.key = std::move(key);
            row.owner = rt_impl->graph.create_child_owner(std::nullopt, est->parent_owner);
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
                rt_impl->report_error(format_js_exception(c));
              }
              JS_FreeValue(c, rendered);
            });

            JS_FreeValue(c, item_fn);
            JS_FreeValue(c, index_fn);
            return row;
          };

          if (est->key_fn_handle != 0) {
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
                rt_impl->graph.untracked(
                    [&]() { kval = JS_Call(c, key_fn, JS_UNDEFINED, 2, kargs); });
                std::string key =
                    JS_IsException(kval) ? std::to_string(i) : js_to_std_string(c, kval);
                if (JS_IsException(kval)) {
                  JS_FreeValue(c, JS_GetException(c));
                }
                JS_FreeValue(c, kval);
                JS_FreeValue(c, idx_val);

                if (auto old_it = old_by_key.find(key); old_it != old_by_key.end()) {
                  EachRow row = std::move(old_it->second);
                  old_by_key.erase(old_it);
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

            for (auto& [k, row] : old_by_key) {
              rt_impl->dispose_each_row(row);
            }
            est->rows = std::move(next_rows);
          } else {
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
        1,
        &data);
    JS_FreeValue(ctx, data);
    return accessor;
  }

  // ---- Callable host components: View, Text, Scroll, Input, Image, Overlay, Native, Window ----
  static JSValue js_host_component(JSContext* ctx,
                                   JSValueConst /*this_val*/,
                                   int argc,
                                   JSValueConst* argv,
                                   int magic) {
    auto* self = from_ctx(ctx);
    Tag tag = static_cast<Tag>(magic);
    NodeId id = self->alloc_node_id();
    self->set_node_tag(id, tag);
    self->ops.push_back(OpCreateElement{id, tag});

    if (tag == Tag::Window) {
      auto& wp = self->window_props[id];
      wp.is_primary = !self->has_primary_window;
      self->has_primary_window = true;
      self->ops.push_back(OpSetWindowProps{id, wp});
    }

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
              if (tag == Tag::Window && key == "children" && JS_IsFunction(ctx, desc.value)) {
                JSValue empty_props = JS_NewObject(ctx);
                JSValue rendered = JS_UNDEFINED;
                self->graph.untracked(
                    [&]() { rendered = JS_Call(ctx, desc.value, JS_UNDEFINED, 1, &empty_props); });
                JS_FreeValue(ctx, empty_props);
                if (!JS_IsException(rendered)) {
                  self->append_static_child(id, rendered);
                } else {
                  self->report_error(format_js_exception(ctx));
                }
                JS_FreeValue(ctx, rendered);
              } else {
                self->apply_prop(id, key, desc.value);
              }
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
    auto* self = from_ctx(ctx);
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;
    JSPropertyDescriptor when_desc{};
    JSValue when_fn = JS_UNDEFINED;
    if (JS_GetOwnProperty(ctx, &when_desc, argv[0], self->atoms.when) > 0) {
      if ((when_desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, when_desc.getter)) {
        when_fn = JS_DupValue(ctx, when_desc.getter);
      } else {
        when_fn = JS_DupValue(ctx, when_desc.value);
      }
      JS_FreeValue(ctx, when_desc.value);
      JS_FreeValue(ctx, when_desc.getter);
      JS_FreeValue(ctx, when_desc.setter);
    }

    JSValue children = JS_GetProperty(ctx, argv[0], self->atoms.children);
    JSValue else_val = JS_GetProperty(ctx, argv[0], self->atoms.else_key);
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
    auto* self = from_ctx(ctx);
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;
    JSPropertyDescriptor of_desc{};
    JSValue of_fn = JS_UNDEFINED;
    if (JS_GetOwnProperty(ctx, &of_desc, argv[0], self->atoms.of) > 0) {
      if ((of_desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, of_desc.getter)) {
        of_fn = JS_DupValue(ctx, of_desc.getter);
      } else {
        of_fn = JS_DupValue(ctx, of_desc.value);
      }
      JS_FreeValue(ctx, of_desc.value);
      JS_FreeValue(ctx, of_desc.getter);
      JS_FreeValue(ctx, of_desc.setter);
    }

    JSValue children = JS_GetProperty(ctx, argv[0], self->atoms.children);
    JSValue key_fn = JS_GetProperty(ctx, argv[0], self->atoms.key);
    JSValue args[3] = {of_fn, children, key_fn};
    JSValue res = js_rt_each(ctx, JS_UNDEFINED, JS_IsFunction(ctx, key_fn) ? 3 : 2, args);
    JS_FreeValue(ctx, of_fn);
    JS_FreeValue(ctx, children);
    JS_FreeValue(ctx, key_fn);
    return res;
  }

  // ---- Dynamic C++ NativeRegistry module bridge ----
  static JSValue js_native_sync_call(JSContext* ctx,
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

  static JSValue js_native_async_call(JSContext* ctx,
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

  static int init_mod_registry(JSContext* ctx, JSModuleDef* m) {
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

  // ---- Native Animated API ----
  static JSValue js_anim_value_set(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValue* data) {
    auto* self = from_ctx(ctx);
    uint32_t aid = 0;
    JS_ToUint32(ctx, &aid, data[0]);
    double v = 0.0;
    if (argc > 0) JS_ToFloat64(ctx, &v, argv[0]);
    self->ops.push_back(OpAnimation{AnimOpSetValue{aid, v}});
    return JS_UNDEFINED;
  }

  static JSValue js_anim_value_stop(JSContext* ctx, JSValueConst, int, JSValueConst*, int, JSValue* data) {
    auto* self = from_ctx(ctx);
    uint32_t aid = 0;
    JS_ToUint32(ctx, &aid, data[0]);
    self->ops.push_back(OpAnimation{AnimOpStop{aid}});
    return JS_UNDEFINED;
  }

  static JSValue js_anim_value_interpolate(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValue* data) {
    if (argc < 2 || !JS_IsArray(argv[0]) || !JS_IsArray(argv[1])) {
      return JS_ThrowTypeError(ctx, "interpolate expects ([inMin, inMax], [outMin, outMax])");
    }
    uint32_t aid = 0;
    JS_ToUint32(ctx, &aid, data[0]);

    double in_min = 0, in_max = 1, out_min = 0, out_max = 1;
    JSValue a0 = JS_GetPropertyUint32(ctx, argv[0], 0);
    JSValue a1 = JS_GetPropertyUint32(ctx, argv[0], 1);
    JSValue b0 = JS_GetPropertyUint32(ctx, argv[1], 0);
    JSValue b1 = JS_GetPropertyUint32(ctx, argv[1], 1);
    JS_ToFloat64(ctx, &in_min, a0);
    JS_ToFloat64(ctx, &in_max, a1);
    JS_ToFloat64(ctx, &out_min, b0);
    JS_ToFloat64(ctx, &out_max, b1);
    JS_FreeValue(ctx, a0);
    JS_FreeValue(ctx, a1);
    JS_FreeValue(ctx, b0);
    JS_FreeValue(ctx, b1);

    bool clamp = true;
    if (argc >= 3 && JS_IsObject(argv[2]) && !JS_IsNull(argv[2])) {
      JSValue cv = JS_GetPropertyStr(ctx, argv[2], "clamp");
      if (!JS_IsUndefined(cv)) clamp = JS_ToBool(ctx, cv) > 0;
      JS_FreeValue(ctx, cv);
    }

    JSValue desc = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(ctx, desc, "__cppsh_anim_id", JS_NewUint32(ctx, aid), JS_PROP_C_W_E);
    JSValue rng = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, rng, 0, JS_NewFloat64(ctx, in_min));
    JS_SetPropertyUint32(ctx, rng, 1, JS_NewFloat64(ctx, in_max));
    JS_SetPropertyUint32(ctx, rng, 2, JS_NewFloat64(ctx, out_min));
    JS_SetPropertyUint32(ctx, rng, 3, JS_NewFloat64(ctx, out_max));
    JS_SetPropertyUint32(ctx, rng, 4, JS_NewBool(ctx, clamp ? 1 : 0));
    JS_DefinePropertyValueStr(ctx, desc, "__cppsh_anim_range", rng, JS_PROP_C_W_E);
    return desc;
  }

  static JSValue js_animated_value(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    double initial = 0.0;
    if (argc > 0 && JS_IsNumber(argv[0])) {
      JS_ToFloat64(ctx, &initial, argv[0]);
    }
    AnimId aid = self->next_anim_id++;
    self->ops.push_back(OpAnimation{AnimOpCreate{aid, initial}});
    self->graph.on_cleanup([self, aid]() { self->ops.push_back(OpAnimation{AnimOpDestroy{aid}}); });

    JSValue obj = JS_NewObject(ctx);
    JSValue id_val = JS_NewUint32(ctx, aid);
    JS_DefinePropertyValueStr(ctx, obj, "__cppsh_anim_id", JS_DupValue(ctx, id_val), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx, obj, "set", JS_NewCFunctionData(ctx, &Impl::js_anim_value_set, 1, 0, 1, &id_val), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx, obj, "stop", JS_NewCFunctionData(ctx, &Impl::js_anim_value_stop, 0, 0, 1, &id_val), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(
        ctx,
        obj,
        "interpolate",
        JS_NewCFunctionData(ctx, &Impl::js_anim_value_interpolate, 3, 0, 1, &id_val),
        JS_PROP_C_W_E);
    JS_FreeValue(ctx, id_val);
    return obj;
  }

  static JSValue js_animated_timing(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 2 || !JS_IsObject(argv[0]) || !JS_IsObject(argv[1])) {
      return JS_ThrowTypeError(ctx, "Animated.timing expects (animValue, config)");
    }
    JSValue id_v = JS_GetProperty(ctx, argv[0], self->atoms.anim_id);
    uint32_t aid = 0;
    if (!JS_IsNumber(id_v) || JS_ToUint32(ctx, &aid, id_v) != 0) {
      JS_FreeValue(ctx, id_v);
      return JS_ThrowTypeError(ctx, "invalid Animated.value");
    }
    JS_FreeValue(ctx, id_v);

    AnimOpStartTiming op;
    op.id = aid;
    JSValue tv = JS_GetPropertyStr(ctx, argv[1], "toValue");
    if (JS_IsNumber(tv)) JS_ToFloat64(ctx, &op.to_value, tv);
    JS_FreeValue(ctx, tv);

    JSValue dv = JS_GetPropertyStr(ctx, argv[1], "duration");
    if (JS_IsNumber(dv)) JS_ToFloat64(ctx, &op.duration_ms, dv);
    JS_FreeValue(ctx, dv);

    JSValue ev = JS_GetPropertyStr(ctx, argv[1], "easing");
    if (JS_IsString(ev)) {
      std::string e = js_to_std_string(ctx, ev);
      if (e == "linear") op.easing = EasingKind::Linear;
      else if (e == "ease-in") op.easing = EasingKind::EaseIn;
      else if (e == "ease-out") op.easing = EasingKind::EaseOut;
      else op.easing = EasingKind::EaseInOut;
    }
    JS_FreeValue(ctx, ev);

    self->ops.push_back(OpAnimation{op});
    return JS_UNDEFINED;
  }

  static JSValue js_animated_spring(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 2 || !JS_IsObject(argv[0]) || !JS_IsObject(argv[1])) {
      return JS_ThrowTypeError(ctx, "Animated.spring expects (animValue, config)");
    }
    JSValue id_v = JS_GetProperty(ctx, argv[0], self->atoms.anim_id);
    uint32_t aid = 0;
    if (!JS_IsNumber(id_v) || JS_ToUint32(ctx, &aid, id_v) != 0) {
      JS_FreeValue(ctx, id_v);
      return JS_ThrowTypeError(ctx, "invalid Animated.value");
    }
    JS_FreeValue(ctx, id_v);

    AnimOpStartSpring op;
    op.id = aid;
    JSValue tv = JS_GetPropertyStr(ctx, argv[1], "toValue");
    if (JS_IsNumber(tv)) JS_ToFloat64(ctx, &op.to_value, tv);
    JS_FreeValue(ctx, tv);

    JSValue sv = JS_GetPropertyStr(ctx, argv[1], "stiffness");
    if (JS_IsNumber(sv)) JS_ToFloat64(ctx, &op.stiffness, sv);
    JS_FreeValue(ctx, sv);

    JSValue dv = JS_GetPropertyStr(ctx, argv[1], "damping");
    if (JS_IsNumber(dv)) JS_ToFloat64(ctx, &op.damping, dv);
    JS_FreeValue(ctx, dv);

    JSValue mv = JS_GetPropertyStr(ctx, argv[1], "mass");
    if (JS_IsNumber(mv)) JS_ToFloat64(ctx, &op.mass, mv);
    JS_FreeValue(ctx, mv);

    self->ops.push_back(OpAnimation{op});
    return JS_UNDEFINED;
  }

  // ---- Native Virtualized List Component (Ring-Buffer + Absolute Positioning!) ----
  static JSValue js_list_component(JSContext* ctx,
                                   JSValueConst /*this_val*/,
                                   int argc,
                                   JSValueConst* argv) {
    auto* self = from_ctx(ctx);
    if (argc < 1 || !JS_IsObject(argv[0])) {
      return JS_ThrowTypeError(ctx, "List expects props object");
    }
    JSValueConst props = argv[0];

    NodeId scroll_id = self->alloc_node_id();
    self->set_node_tag(scroll_id, Tag::Scroll);
    self->ops.push_back(OpCreateElement{scroll_id, Tag::Scroll});

    self->event_masks[scroll_id].set(EventMask::kScroll, true);
    self->ops.push_back(OpSetEventMask{scroll_id, self->event_masks[scroll_id]});

    {
      JSValue st_val = JS_GetProperty(ctx, props, self->atoms.style);
      if (JS_IsObject(st_val) && !JS_IsNull(st_val)) {
        self->apply_prop(scroll_id, "style", st_val);
      }
      JS_FreeValue(ctx, st_val);

      JSValue on_scr = JS_GetPropertyStr(ctx, props, "onScroll");
      if (JS_IsFunction(ctx, on_scr)) {
        self->apply_prop(scroll_id, "onScroll", on_scr);
      }
      JS_FreeValue(ctx, on_scr);
    }

    NodeId spacer_id = self->alloc_node_id();
    self->set_node_tag(spacer_id, Tag::View);
    self->ops.push_back(OpCreateElement{spacer_id, Tag::View});
    self->ops.push_back(OpInsertChild{scroll_id, spacer_id, kInvalidNodeId});

    uint32_t sid = self->next_state_id++;
    auto state = std::make_unique<ListState>();
    ListState* st = state.get();
    st->scroll_id = scroll_id;
    st->spacer_id = spacer_id;
    st->parent_owner = self->graph.current_owner();

    {
      JSPropertyDescriptor desc{};
      if (JS_GetOwnProperty(ctx, &desc, props, self->atoms.data) > 0) {
        if ((desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, desc.getter)) {
          st->data_accessor_handle = self->retain(desc.getter);
        } else {
          st->data_accessor_handle = self->retain(desc.value);
        }
        JS_FreeValue(ctx, desc.value);
        JS_FreeValue(ctx, desc.getter);
        JS_FreeValue(ctx, desc.setter);
      }
    }

    {
      JSValue rfn = JS_GetProperty(ctx, props, self->atoms.renderItem);
      if (!JS_IsFunction(ctx, rfn)) {
        JS_FreeValue(ctx, rfn);
        rfn = JS_GetProperty(ctx, props, self->atoms.children);
      }
      if (JS_IsFunction(ctx, rfn)) {
        st->render_fn_handle = self->retain(rfn);
      }
      JS_FreeValue(ctx, rfn);
    }

    {
      JSValue ih = JS_GetProperty(ctx, props, self->atoms.itemHeight);
      if (JS_IsNumber(ih)) {
        double v = 48.0;
        JS_ToFloat64(ctx, &v, ih);
        if (v > 1.0) st->item_height = static_cast<float>(v);
      }
      JS_FreeValue(ctx, ih);

      JSValue os = JS_GetProperty(ctx, props, self->atoms.overscan);
      if (JS_IsNumber(os)) {
        int32_t v = 4;
        JS_ToInt32(ctx, &v, os);
        st->overscan = std::max(0, v);
      }
      JS_FreeValue(ctx, os);
    }

    double init_vh = 640.0;
    {
      JSValue evh = JS_GetProperty(ctx, props, self->atoms.estimatedViewportHeight);
      if (JS_IsNumber(evh)) {
        double v = 640.0;
        JS_ToFloat64(ctx, &v, evh);
        if (v > 0.0) init_vh = v;
      }
      JS_FreeValue(ctx, evh);
    }

    st->scroll_y_sig = self->graph.create_signal();
    st->viewport_h_sig = self->graph.create_signal();
    JSValue zero_v = JS_NewFloat64(ctx, 0.0);
    JSValue vh_v = JS_NewFloat64(ctx, init_vh);
    self->set_signal_val(st->scroll_y_sig, zero_v);
    self->set_signal_val(st->viewport_h_sig, vh_v);
    JS_FreeValue(ctx, zero_v);
    JS_FreeValue(ctx, vh_v);

    self->list_states[sid] = std::move(state);

    self->graph.on_cleanup([self, sid]() {
      auto it = self->list_states.find(sid);
      if (it == self->list_states.end()) return;
      auto st_ptr = std::move(it->second);
      self->list_states.erase(it);
      st_ptr->disposed = true;
      for (auto& slot : st_ptr->pool) {
        self->dispose_each_row(slot.row);
      }
      st_ptr->pool.clear();
      self->free_signal(st_ptr->scroll_y_sig);
      self->free_signal(st_ptr->viewport_h_sig);
      self->release(st_ptr->data_accessor_handle);
      self->release(st_ptr->render_fn_handle);
      self->release(st_ptr->last_data_handle);
    });

    self->graph.create_effect([self, sid]() {
      auto it = self->list_states.find(sid);
      if (it == self->list_states.end()) return;
      ListState* st = it->second.get();
      if (st->disposed || st->render_fn_handle == 0) return;

      self->graph.track_signal(st->scroll_y_sig);
      self->graph.track_signal(st->viewport_h_sig);

      double scroll_y = 0.0;
      double viewport_h = 640.0;
      JS_ToFloat64(self->ctx, &scroll_y, self->get_signal_val(st->scroll_y_sig));
      JS_ToFloat64(self->ctx, &viewport_h, self->get_signal_val(st->viewport_h_sig));

      JSValueConst data_acc = self->get_retained(st->data_accessor_handle);
      JSValue data_val = JS_IsFunction(self->ctx, data_acc)
                             ? JS_Call(self->ctx, data_acc, JS_UNDEFINED, 0, nullptr)
                             : JS_DupValue(self->ctx, data_acc);
      if (JS_IsException(data_val)) {
        self->report_error(format_js_exception(self->ctx));
        JS_FreeValue(self->ctx, data_val);
        return;
      }

      uint32_t total = 0;
      if (JS_IsArray(data_val)) {
        JSValue lv = JS_GetProperty(self->ctx, data_val, self->atoms.length);
        JS_ToUint32(self->ctx, &total, lv);
        JS_FreeValue(self->ctx, lv);
      }

      int first = static_cast<int>(std::floor(scroll_y / static_cast<double>(st->item_height))) -
                  st->overscan;
      if (first < 0) first = 0;
      int visible =
          static_cast<int>(std::ceil(viewport_h / static_cast<double>(st->item_height))) +
          st->overscan * 2 + 1;
      uint32_t start_idx = std::min(static_cast<uint32_t>(first), total);
      uint32_t end_idx = std::min(start_idx + static_cast<uint32_t>(std::max(0, visible)), total);
      uint32_t count = end_idx - start_idx;

      bool same_data = (st->last_data_handle != 0) &&
                       js_strict_equal(self->ctx, self->get_retained(st->last_data_handle), data_val);

      if (same_data && start_idx == st->last_start && end_idx == st->last_end &&
          total == st->last_total) {
        JS_FreeValue(self->ctx, data_val);
        return;
      }

      if (total != st->last_total) {
        Style spacer_style;
        spacer_style.position = PositionType::Relative;
        spacer_style.height = Dimension::points(static_cast<float>(total) * st->item_height);
        self->ops.push_back(OpSetStyle{st->spacer_id, spacer_style});
      }

      st->last_start = start_idx;
      st->last_end = end_idx;
      st->last_total = total;
      self->set_retained(st->last_data_handle, data_val);

      while (st->pool.size() > count) {
        auto slot = std::move(st->pool.back());
        st->pool.pop_back();
        if (slot.root_node_id != kInvalidNodeId) {
          self->ops.push_back(OpRemoveChild{st->spacer_id, slot.root_node_id});
        }
        self->dispose_each_row(slot.row);
      }

      std::vector<uint8_t> index_covered(count, 0);
      std::vector<size_t> free_slots;
      free_slots.reserve(st->pool.size());

      self->graph.batch([&]() {
        for (size_t s = 0; s < st->pool.size(); ++s) {
          auto& slot = st->pool[s];
          if (slot.bound_index >= static_cast<int64_t>(start_idx) &&
              slot.bound_index < static_cast<int64_t>(end_idx)) {
            uint32_t offset = static_cast<uint32_t>(slot.bound_index) - start_idx;
            index_covered[offset] = 1;
            if (!same_data) {
              JSValue item = JS_GetPropertyUint32(
                  self->ctx, data_val, static_cast<uint32_t>(slot.bound_index));
              if (!js_strict_equal(self->ctx, self->get_signal_val(slot.row.item_sig), item)) {
                self->set_signal_val(slot.row.item_sig, item);
                self->graph.notify_signal(slot.row.item_sig);
              }
              JS_FreeValue(self->ctx, item);
            }
          } else {
            free_slots.push_back(s);
          }
        }

        size_t free_cursor = 0;
        for (uint32_t offset = 0; offset < count; ++offset) {
          if (index_covered[offset]) continue;
          uint32_t real_idx = start_idx + offset;
          JSValue item = JS_GetPropertyUint32(self->ctx, data_val, real_idx);

          if (free_cursor < free_slots.size()) {
            auto& slot = st->pool[free_slots[free_cursor++]];
            slot.bound_index = real_idx;
            if (slot.root_node_id != kInvalidNodeId) {
              self->ops.push_back(OpSetSlotOffset{
                  slot.root_node_id, static_cast<float>(real_idx) * st->item_height, st->item_height});
            }
            if (!js_strict_equal(self->ctx, self->get_signal_val(slot.row.item_sig), item)) {
              self->set_signal_val(slot.row.item_sig, item);
              self->graph.notify_signal(slot.row.item_sig);
            }
            JSValue idx_v = JS_NewUint32(self->ctx, real_idx);
            if (!js_strict_equal(self->ctx, self->get_signal_val(slot.row.index_sig), idx_v)) {
              self->set_signal_val(slot.row.index_sig, idx_v);
              self->graph.notify_signal(slot.row.index_sig);
            }
            JS_FreeValue(self->ctx, idx_v);
          } else {
            ListSlot slot;
            slot.bound_index = real_idx;
            slot.row.owner = self->graph.create_child_owner(std::nullopt, st->parent_owner);
            slot.row.item_sig = self->graph.create_signal();
            slot.row.index_sig = self->graph.create_signal();
            JSValue item_fn = self->make_signal_js(slot.row.item_sig, item);
            JSValue idx_v = JS_NewUint32(self->ctx, real_idx);
            JSValue index_fn = self->make_signal_js(slot.row.index_sig, idx_v);
            JS_FreeValue(self->ctx, idx_v);

            slot.row.item_fn_handle = self->retain(item_fn);
            slot.row.index_fn_handle = self->retain(index_fn);

            self->graph.run_with_owner(slot.row.owner, [&]() {
              JSValueConst rfn = self->get_retained(st->render_fn_handle);
              JSValue args[2] = {item_fn, index_fn};
              JSValue rendered = JS_Call(self->ctx, rfn, JS_UNDEFINED, 2, args);
              if (!JS_IsException(rendered)) {
                slot.row.result_handle = self->retain(rendered);
                NodeId nid = self->unwrap_node(rendered);
                if (nid != kInvalidNodeId) {
                  slot.root_node_id = nid;
                  self->ops.push_back(OpSetSlotOffset{
                      nid, static_cast<float>(real_idx) * st->item_height, st->item_height});
                  self->ops.push_back(OpInsertChild{st->spacer_id, nid, kInvalidNodeId});
                }
              } else {
                self->report_error(format_js_exception(self->ctx));
              }
              JS_FreeValue(self->ctx, rendered);
            });

            JS_FreeValue(self->ctx, item_fn);
            JS_FreeValue(self->ctx, index_fn);
            st->pool.push_back(std::move(slot));
          }

          JS_FreeValue(self->ctx, item);
        }
      });

      JS_FreeValue(self->ctx, data_val);
    });

    return self->wrap_node(scroll_id);
  }

  // ---- Built-in ES Module initializers ----
  static int init_mod_cppsh(JSContext* ctx, JSModuleDef* m) {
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
    export_host("Scroll", Tag::Scroll);
    export_host("Input", Tag::Input);
    export_host("Image", Tag::Image);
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
    JS_SetModuleExport(
        ctx, m, "template", JS_NewCFunction(ctx, &Impl::js_rt_template, "template", 1));
    JS_SetModuleExport(ctx, m, "clone", JS_NewCFunction(ctx, &Impl::js_rt_clone, "clone", 1));
    JS_SetModuleExport(ctx, m, "spread", JS_NewCFunction(ctx, &Impl::js_rt_spread, "spread", 2));
    JS_SetModuleExport(ctx, m, "merge", JS_NewCFunction(ctx, &Impl::js_rt_merge, "merge", 2));
    return 0;
  }

  static int init_mod_desktop(JSContext* ctx, JSModuleDef* m) {
    JS_SetModuleExport(ctx,
                       m,
                       "Window",
                       JS_NewCFunctionMagic(ctx,
                                            &Impl::js_host_component,
                                            "Window",
                                            1,
                                            JS_CFUNC_generic_magic,
                                            static_cast<int>(Tag::Window)));
    return 0;
  }

  static JSModuleDef* module_loader(JSContext* ctx, const char* module_name, void* /*opaque*/) {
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
                              "Scroll",
                              "Input",
                              "Image",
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
      JS_AddModuleExport(ctx, m, "Window");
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

  Impl(std::shared_ptr<const NativeRegistry> reg, JsHostServices svc)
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

    JS_FreeValue(ctx, global);
  }

  ~Impl() {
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
    hover_in_handlers.clear();
    hover_out_handlers.clear();
    focus_handlers.clear();
    blur_handlers.clear();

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
};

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
  return dispatch_zero_arg_handler(
      impl_->ctx, impl_->graph, impl_->focus_handlers, impl_->retained, node_id,
      [this]() { return drain_jobs(); });
}

JsEvalResult JsRuntime::dispatch_blur(NodeId node_id) {
  return dispatch_zero_arg_handler(
      impl_->ctx, impl_->graph, impl_->blur_handlers, impl_->retained, node_id,
      [this]() { return drain_jobs(); });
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

JsEvalResult JsRuntime::dispatch_key_down(NodeId node_id, const KeyEvent& key_event) {
  auto it = impl_->key_down_handlers.find(node_id);
  if (it == impl_->key_down_handlers.end()) return JsEvalResult{true, {}};
  JSValueConst fn = impl_->get_retained(it->second);
  if (!JS_IsFunction(impl_->ctx, fn)) return JsEvalResult{true, {}};

  JSValue ev = JS_NewObject(impl_->ctx);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "key", JS_NewString(impl_->ctx, key_event.key.c_str()), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "ctrl", JS_NewBool(impl_->ctx, key_event.ctrl ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "shift", JS_NewBool(impl_->ctx, key_event.shift ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "alt", JS_NewBool(impl_->ctx, key_event.alt ? 1 : 0), JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(
      impl_->ctx, ev, "meta", JS_NewBool(impl_->ctx, key_event.meta ? 1 : 0), JS_PROP_C_W_E);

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

void JsRuntime::set_log_sink(LogSink sink) {
  impl_->log_sink = std::move(sink);
}

uint32_t JsRuntime::allocated_node_count() const noexcept {
  return impl_->total_allocated_nodes;
}

}  // namespace cppsh
