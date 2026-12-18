#pragma once

#include "cppsh/core/keymap.hpp"
#include "cppsh/js/runtime.hpp"

#include "atoms.hpp"
#include "protocol.hpp"

#include <quickjs.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cppsh {

inline constexpr const char* kGcRootProp = "__cppsh_gc_root__";

inline std::string js_to_std_string(JSContext* ctx, JSValueConst val) {
  size_t len = 0;
  const char* s = JS_ToCStringLen(ctx, &len, val);
  if (!s) return {};
  std::string out(s, len);
  JS_FreeCString(ctx, s);
  return out;
}

inline std::string format_js_exception(JSContext* ctx) {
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
  if (tag_name == "text" || tag_name == "span") {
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
  if (tag_name == "icon") {
    out = Tag::Icon;
    return true;
  }
  if (tag_name == "selectable") {
    out = Tag::Selectable;
    return true;
  }
  return false;
}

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

  struct HeightFenwick {
    std::vector<double> heights;
    std::vector<double> tree;
    double total_height = 0.0;

    [[nodiscard]] size_t size() const noexcept { return heights.size(); }
    [[nodiscard]] double total() const noexcept { return total_height; }
    [[nodiscard]] double at(size_t i) const noexcept { return heights[i]; }

    void clear() {
      heights.clear();
      tree.clear();
      total_height = 0.0;
    }

    void rebuild(std::vector<double> next_heights) {
      heights = std::move(next_heights);
      size_t n = heights.size();
      tree.assign(n + 1, 0.0);
      total_height = 0.0;
      for (size_t i = 0; i < n; ++i) {
        double h = std::max(0.0, heights[i]);
        heights[i] = h;
        total_height += h;
        size_t idx = i + 1;
        tree[idx] += h;
        size_t parent = idx + (idx & (~idx + 1));
        if (parent <= n) {
          tree[parent] += tree[idx];
        }
      }
    }

    void push_back(double h) {
      h = std::max(0.0, h);
      size_t n = heights.size();
      heights.push_back(h);
      total_height += h;
      size_t new_idx = n + 1;
      if (tree.empty()) {
        tree.push_back(0.0);
      }
      double sum = h;
      size_t lsb = new_idx & (~new_idx + 1);
      for (size_t step = 1; step < lsb; step <<= 1) {
        sum += tree[new_idx - step];
      }
      tree.push_back(sum);
    }

    double update(size_t i, double new_h) {
      new_h = std::max(0.0, new_h);
      double delta = new_h - heights[i];
      if (std::fabs(delta) <= 1e-6) return 0.0;
      heights[i] = new_h;
      total_height += delta;
      size_t n = heights.size();
      for (size_t idx = i + 1; idx <= n; idx += (idx & (~idx + 1))) {
        tree[idx] += delta;
      }
      return delta;
    }

    [[nodiscard]] double prefix_sum(size_t count) const noexcept {
      size_t n = heights.size();
      size_t idx = std::min(count, n);
      double sum = 0.0;
      for (; idx > 0; idx -= (idx & (~idx + 1))) {
        sum += tree[idx];
      }
      return sum;
    }

    // Largest pos in [0, n] with prefix_sum(pos) <= target_y (O(log N) binary lifting).
    [[nodiscard]] size_t find_index_for_offset(double target_y) const noexcept {
      size_t n = heights.size();
      if (n == 0 || target_y <= 0.0) return 0;
      size_t pos = 0;
      double acc = 0.0;
      size_t bit = 1;
      while ((bit << 1) <= n) bit <<= 1;
      for (; bit > 0; bit >>= 1) {
        size_t next = pos + bit;
        if (next <= n && acc + tree[next] <= target_y) {
          pos = next;
          acc += tree[next];
        }
      }
      return pos;
    }
  };

  struct ListSlot {
    int64_t bound_index = -1;
    NodeId root_node_id = kInvalidNodeId;
    float last_slot_top = -1.0f;
    EachRow row;
  };

  struct ListState {
    NodeId scroll_id = kInvalidNodeId;
    NodeId spacer_id = kInvalidNodeId;
    uint32_t data_accessor_handle = 0;
    uint32_t render_fn_handle = 0;
    uint32_t key_fn_handle = 0;
    uint32_t stick_to_bottom_accessor_handle = 0;
    uint32_t sticky_indices_accessor_handle = 0;
    std::optional<OwnerId> parent_owner;
    float item_height = 48.0f;
    bool is_variable_height = false;
    float estimated_item_height = 48.0f;
    bool stick_to_bottom = false;
    bool pinned_to_bottom = false;
    int overscan = 4;
    SignalId scroll_y_sig{};
    SignalId viewport_h_sig{};
    std::vector<ListSlot> pool;
    uint32_t last_start = UINT32_MAX;
    uint32_t last_end = UINT32_MAX;
    uint32_t last_total = UINT32_MAX;
    uint32_t last_data_handle = 0;
    bool disposed = false;

    // Variable-height state (unused on fixed-itemHeight fast path)
    HeightFenwick heights;
    std::vector<uint8_t> measured_flags;
    double current_scroll_y = 0.0;
    double current_viewport_h = 640.0;
    double last_spacer_height = -1.0;
    bool need_emit_scroll_offset = false;
    bool pending_scroll_animated = false;
    bool has_emitted_initial_scroll_offset = false;
    int64_t pending_target_index = -1;
    double pending_target_view_pos = 0.0;
    bool pending_target_nearest = false;
    double pending_target_offset = 0.0;

    // Sticky header state (zero cost when stickyHeaderIndices is unset)
    std::vector<uint32_t> sticky_indices;
    NodeId sticky_wrapper_id = kInvalidNodeId;
    ListSlot sticky_slot;
    int64_t active_sticky_index = -1;
    float last_sticky_top = -1.0f;
    float sticky_measured_height = 0.0f;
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

  struct HostSubscription {
    std::string module;
    std::string event;
    uint32_t fn_handle = 0;
  };

  struct PopupMenuHandlers {
    std::unordered_map<std::string, uint32_t> select_handlers;
    uint32_t close_handle = 0;
  };

  struct WebSocketState {
    uint64_t id = 0;
    std::string url;
    std::string protocol;
    std::string extensions;
    uint8_t ready_state = 0;  // 0=CONNECTING, 1=OPEN, 2=CLOSING, 3=CLOSED
    bool binary_as_uint8array = false;
    uint32_t self_handle = 0;
    uint32_t onopen_handle = 0;
    uint32_t onmessage_handle = 0;
    uint32_t onerror_handle = 0;
    uint32_t onclose_handle = 0;
    std::vector<uint32_t> listeners[4];  // 0=open, 1=message, 2=error, 3=close
  };

  struct ClonedBlock {
    NodeId base_id = kInvalidNodeId;
    uint32_t count = 0;
    std::vector<NodeId> ids;
  };

  JSRuntime* rt = nullptr;
  JSContext* ctx = nullptr;
  JSClassID node_class_id = 0;
  JSClassID ws_class_id = 0;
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

  NodeId next_node_id = kRootNodeId + 1;
  std::vector<NodeId> free_node_ids;
  std::vector<NodeId> pending_free_node_ids;
  uint32_t total_allocated_nodes = 0;

  bool has_primary_window = false;
  NodeId primary_window_id = kInvalidNodeId;
  NodeId focused_node = kInvalidNodeId;

  struct ModalOverlayEntry {
    NodeId overlay_id = kInvalidNodeId;
    NodeId saved_focus = kInvalidNodeId;
    bool provisional_focus = false;
  };
  std::vector<ModalOverlayEntry> modal_overlays;
  std::vector<NodeId> nonmodal_overlays;
  std::unordered_map<NodeId, NodeId> overlay_pre_open_focus;
  uint32_t live_overlay_count = 0;
  std::unordered_map<NodeId, EventMask> event_masks;
  std::unordered_map<NodeId, uint32_t> press_handlers;
  std::unordered_map<NodeId, uint32_t> change_text_handlers;
  std::unordered_map<NodeId, uint32_t> submit_handlers;
  std::unordered_map<NodeId, uint32_t> scroll_handlers;
  std::unordered_map<NodeId, uint32_t> dismiss_handlers;
  std::unordered_map<NodeId, uint32_t> close_handlers;
  std::unordered_map<NodeId, uint32_t> native_event_handlers;
  std::unordered_map<NodeId, uint32_t> paste_handlers;
  std::unordered_map<NodeId, uint32_t> bounds_change_handlers;
  std::unordered_map<NodeId, uint32_t> key_down_handlers;
  std::unordered_map<NodeId, uint32_t> key_up_handlers;
  std::unordered_map<NodeId, uint32_t> hover_in_handlers;
  std::unordered_map<NodeId, uint32_t> hover_out_handlers;
  std::unordered_map<NodeId, uint32_t> focus_handlers;
  std::unordered_map<NodeId, uint32_t> blur_handlers;
  std::unordered_map<NodeId, uint32_t> pointer_down_handlers;
  std::unordered_map<NodeId, uint32_t> pointer_move_handlers;
  std::unordered_map<NodeId, uint32_t> pointer_up_handlers;
  std::unordered_map<NodeId, uint32_t> context_menu_handlers;
  struct FocusScopeEntry {
    NodeId scope_id = kInvalidNodeId;
    bool trapped = true;
    bool restore_focus = true;
    bool auto_focus = true;
    bool active = false;
    bool provisional_focus = false;
    NodeId saved_focus = kInvalidNodeId;
  };

  struct KeymapBinding {
    Keystroke stroke;
    KeymapWhen when = KeymapWhen::Always;
    uint32_t handler_handle = 0;
    bool prevent_default = true;
  };

  struct KeymapRegistration {
    uint64_t id = 0;
    std::vector<KeymapBinding> bindings;
  };

  std::unordered_map<NodeId, uint32_t> file_drop_handlers;
  std::unordered_map<NodeId, uint32_t> selection_change_handlers;
  std::unordered_map<NodeId, uint32_t> input_selection_change_handlers;
  std::unordered_map<int32_t, NodeId> pointer_captures;
  std::unordered_map<NodeId, FocusScopeEntry> focus_scopes;
  std::vector<NodeId> active_focus_scopes;
  uint64_t next_keymap_id = 1;
  std::vector<KeymapRegistration> keymaps;

  std::unordered_map<NodeId, TextProps> text_props;
  std::unordered_map<NodeId, SelectableProps> selectable_props;
  std::unordered_map<NodeId, ScrollConfig> scroll_configs;
  std::unordered_map<NodeId, InputProps> input_props;
  std::unordered_map<NodeId, ImageProps> image_props;
  std::unordered_map<NodeId, IconProps> icon_props;
  std::unordered_map<NodeId, OverlayProps> overlay_props;
  std::unordered_map<NodeId, WindowProps> window_props;
  std::unordered_map<NodeId, NativeProps> native_props;
  std::unordered_map<NodeId, StateStyleSet> state_styles;

  std::unordered_map<NodeId, ParentChildren> parent_children;
  static constexpr uint8_t kDeadTag = 0xFF;
  static constexpr uint8_t kTextFragmentTag = 0xFE;
  std::vector<uint8_t> node_tags;
  std::vector<uint8_t> node_style_focusable;
  std::vector<NodeId> node_parents;
  std::vector<std::vector<NodeId>> node_children;
  std::unordered_map<NodeId, ClonedBlock> cloned_blocks;

  uint32_t next_state_id = 1;
  std::unordered_map<uint32_t, std::unique_ptr<EachState>> each_states;
  std::unordered_map<uint32_t, std::unique_ptr<CondState>> cond_states;
  std::unordered_map<uint32_t, std::unique_ptr<ListState>> list_states;
  uint32_t dynamic_list_count = 0;
  std::unordered_map<uint32_t, std::unique_ptr<ErrorBoundaryState>> error_boundaries;

  std::vector<std::shared_ptr<const TemplateDef>> templates;

  uint32_t next_context_id = 1;
  std::unordered_map<uint32_t, uint32_t> context_defaults;

  EnvState current_env{};
  SignalId env_window_size_sig{};
  SignalId env_color_scheme_sig{};
  SignalId env_scale_factor_sig{};

  std::unordered_map<std::string, std::string> fallback_storage;

  AnimId next_anim_id = 1;

  uint32_t next_timer_id = 1;
  std::unordered_map<uint32_t, TimerEntry> timers;
  uint64_t next_promise_id = 1;
  std::unordered_map<uint64_t, PendingPromise> pending_promises;
  uint64_t next_host_sub_id = 1;
  std::unordered_map<uint64_t, HostSubscription> host_subscriptions;
  uint64_t next_menu_id = 1;
  std::unordered_map<uint64_t, PopupMenuHandlers> popup_menus;
  std::unordered_map<uint64_t, std::string> pending_copy_texts;
  uint64_t next_ws_id = 1;
  std::unordered_map<uint64_t, std::unique_ptr<WebSocketState>> websockets;

  std::unordered_map<JSModuleDef*, const NativeModuleSpec*> module_specs;

  // ---- Test Driver state (testing_js.cpp) ----
  std::unordered_map<std::string, NodeId> test_id_index;
  std::unordered_map<NodeId, std::string> node_test_ids;
  std::unordered_map<std::string, uint32_t> module_mock_handles;
  std::unordered_map<JSModuleDef*, std::string> mock_module_names;
  uint32_t test_http_handler = 0;
  uint32_t test_ws_handler = 0;

  struct RegisteredTest {
    std::string suite;
    std::string name;
    uint32_t fn_handle = 0;
  };
  struct TestHook {
    std::string suite;
    uint32_t fn_handle = 0;
  };
  std::vector<RegisteredTest> registered_tests;
  std::vector<TestHook> before_each_hooks;
  std::vector<TestHook> after_each_hooks;
  std::string current_suite;

  std::vector<Op> ops;
  LogSink log_sink;

  // ---- Inline hot helpers ----
  static Impl* from_ctx(JSContext* ctx) noexcept {
    return static_cast<Impl*>(JS_GetContextOpaque(ctx));
  }

  inline void set_node_tag(NodeId id, Tag tag) {
    if (id >= node_tags.size()) {
      node_tags.resize(static_cast<size_t>(id) + 1, kDeadTag);
    }
    node_tags[id] = static_cast<uint8_t>(tag);
  }
  inline void set_text_fragment_alive(NodeId id) {
    if (id >= node_tags.size()) {
      node_tags.resize(static_cast<size_t>(id) + 1, kDeadTag);
    }
    node_tags[id] = kTextFragmentTag;
  }
  inline bool is_node_alive(NodeId id) const noexcept {
    return id < node_tags.size() && node_tags[id] != kDeadTag;
  }
  inline bool has_node_tag(NodeId id) const noexcept {
    return id < node_tags.size() && node_tags[id] != kDeadTag && node_tags[id] != kTextFragmentTag;
  }
  inline Tag get_node_tag(NodeId id) const noexcept {
    return has_node_tag(id) ? static_cast<Tag>(node_tags[id]) : Tag::View;
  }
  inline void clear_node_tag(NodeId id) noexcept {
    if (id < node_tags.size()) node_tags[id] = kDeadTag;
    if (id < node_style_focusable.size()) node_style_focusable[id] = 0;
  }

  inline void set_node_style_focusable(NodeId id, bool focusable) {
    if (id >= node_style_focusable.size()) {
      node_style_focusable.resize(static_cast<size_t>(id) + 1, 0);
    }
    node_style_focusable[id] = focusable ? 1 : 0;
  }

  inline void set_node_parent(NodeId child, NodeId parent) {
    if (child >= node_parents.size()) {
      node_parents.resize(static_cast<size_t>(child) + 1, kInvalidNodeId);
    }
    node_parents[child] = parent;
  }
  inline NodeId get_node_parent(NodeId child) const noexcept {
    return (child < node_parents.size()) ? node_parents[child] : kInvalidNodeId;
  }

  void emit_insert_child(NodeId parent, NodeId child, NodeId before = kInvalidNodeId) {
    if (parent != kInvalidNodeId && child != kInvalidNodeId) {
      NodeId old_parent = get_node_parent(child);
      if (old_parent != kInvalidNodeId && old_parent < node_children.size()) {
        std::erase(node_children[old_parent], child);
      }
      if (parent >= node_children.size()) {
        node_children.resize(static_cast<size_t>(parent) + 1);
      }
      auto& kids = node_children[parent];
      if (before != kInvalidNodeId) {
        auto it = std::find(kids.begin(), kids.end(), before);
        kids.insert(it, child);
      } else {
        kids.push_back(child);
      }
      set_node_parent(child, parent);
      if (live_overlay_count > 0 || !focus_scopes.empty()) {
        on_subtree_attached(child);
      }
    }
    ops.push_back(OpInsertChild{parent, child, before});
  }

  void emit_remove_child(NodeId parent, NodeId child) {
    if (!modal_overlays.empty() || !active_focus_scopes.empty()) {
      on_subtree_detached(child);
    }
    if (parent != kInvalidNodeId && parent < node_children.size()) {
      std::erase(node_children[parent], child);
    }
    if (get_node_parent(child) == parent) {
      set_node_parent(child, kInvalidNodeId);
    }
    ops.push_back(OpRemoveChild{parent, child});
  }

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

  void free_signal(SignalId id) {
    if (id.valid() && id.index < signal_values.size()) {
      JS_FreeValue(ctx, signal_values[id.index]);
      signal_values[id.index] = JS_UNDEFINED;
    }
    graph.dispose_signal(id);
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

  void set_pointer_capture(NodeId id, int32_t pointer_id) {
    if (id == kInvalidNodeId || (id != kRootNodeId && !has_node_tag(id))) return;
    auto it = pointer_captures.find(pointer_id);
    if (it != pointer_captures.end()) {
      if (it->second == id) return;
      ops.push_back(OpSetPointerCapture{it->second, pointer_id, false});
    }
    pointer_captures[pointer_id] = id;
    ops.push_back(OpSetPointerCapture{id, pointer_id, true});
  }

  void release_pointer_capture(NodeId id, int32_t pointer_id) {
    auto it = pointer_captures.find(pointer_id);
    if (it != pointer_captures.end() && it->second == id) {
      pointer_captures.erase(it);
      ops.push_back(OpSetPointerCapture{id, pointer_id, false});
    }
  }

  [[nodiscard]] bool has_pointer_capture(NodeId id, int32_t pointer_id) const noexcept {
    auto it = pointer_captures.find(pointer_id);
    return it != pointer_captures.end() && it->second == id;
  }

  [[nodiscard]] NodeId pointer_capture_target(int32_t pointer_id) const noexcept {
    auto it = pointer_captures.find(pointer_id);
    return (it != pointer_captures.end()) ? it->second : kInvalidNodeId;
  }

  // ---- Lifecycle & GC (runtime.cpp) ----
  Impl(std::shared_ptr<const NativeRegistry> reg, JsHostServices svc);
  ~Impl();
  static void gc_root_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func);
  static void node_finalizer(JSRuntime* rt, JSValue val);
  static JSValue js_node_focus(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_blur(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_get_caret_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_measure(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_scroll_to(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_scroll_to_end(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_scroll_to_index(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  ListState* find_list_by_scroll_id(NodeId scroll_id) noexcept;
  double compute_list_index_target_y(const ListState& st,
                                     size_t idx,
                                     double view_pos,
                                     bool nearest,
                                     double extra_offset,
                                     double viewport_h,
                                     double current_y) const noexcept;
  JsEvalResult set_focus_internal(NodeId target_id, bool emit_op, bool report_errors);
  JsEvalResult focus_with_modal_trap(NodeId requested_id,
                                     bool emit_op_when_allowed,
                                     bool report_errors);
  bool is_overlay_modal(NodeId id) const noexcept;
  bool is_attached_to_root(NodeId id) const noexcept;
  bool is_descendant_of(NodeId id, NodeId ancestor) const noexcept;
  bool is_tab_focusable(NodeId id) const noexcept;
  void collect_focusable_descendants(NodeId root_id, std::vector<NodeId>& out) const;
  void activate_modal_overlay(NodeId ov_id);
  void deactivate_modal_overlay(NodeId ov_id);
  void activate_focus_scope(NodeId scope_id);
  void deactivate_focus_scope(NodeId scope_id);
  void remove_keymap(uint64_t keymap_id);
  void on_subtree_attached(NodeId child);
  void on_subtree_detached(NodeId child);
  void check_provisional_modal_focus(NodeId id);
  JsEvalResult advance_tab_focus(NodeId target, bool backward, bool report_errors);
  static JSValue js_node_get_selection(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_set_selection(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_insert_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_register_keymap(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_keymap_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_node_set_pointer_capture(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_release_pointer_capture(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_node_has_pointer_capture(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  JSValue make_pointer_event_js(NodeId target_id, const PointerEvent& event);
  static int init_mod_cppsh(JSContext* ctx, JSModuleDef* m);
  static int init_mod_rt(JSContext* ctx, JSModuleDef* m);
  static int init_mod_desktop(JSContext* ctx, JSModuleDef* m);
  static JSModuleDef* module_loader(JSContext* ctx, const char* module_name, void* opaque);
  JsEvalResult dispatch_key_event(NodeId node_id,
                                  const KeyEvent& key_event,
                                  bool is_down,
                                  bool apply_input_default,
                                  std::function<JsEvalResult()> drain_fn);

  // ---- Reactive JS bindings & Context & ErrorBoundary (reactive_js.cpp) ----
  JSValue make_signal_js(SignalId id, JSValueConst initial);
  JSValue make_readonly_signal_js(SignalId id);
  void sync_env_signals(const EnvState& env);
  static JSValue js_signal_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_signal_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_signal_update(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_signal(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_computed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_effect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_batch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_untracked(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_cleanup(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_context_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_context_provider(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_create_context(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_error_boundary(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_mount(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

  // ---- DOM / cppsh:rt / Host components (dom.cpp) ----
  void destroy_js_value_nodes(JSValueConst val);
  void destroy_node_subtree(NodeId id);
  void dispose_each_row(EachRow& row);
  void collect_value_nodes(JSValueConst val, std::vector<NodeId>& out);
  NodeId find_next_anchor(NodeId parent_id, size_t after_slot_index) const;
  void append_static_child(NodeId parent_id, JSValueConst child_val);
  void insert_dynamic_child(NodeId parent_id, JSValueConst accessor_val);
  std::string resolve_asset_path(const std::string& raw) const;
  void apply_prop(NodeId id, std::string_view key, JSValueConst val);
  bool compile_template_node(JSValueConst spec, int32_t parent_idx, TemplateDef& out);
  static JSValue js_rt_element(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_template(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_clone(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_spread(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_merge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_append(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_insert(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_prop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_bind_prop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_component(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_cond(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_rt_each(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_host_component(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
  void set_node_test_id(NodeId id, JSValueConst val);
  void remove_node_test_id(NodeId id) noexcept;

  // ---- Test Driver module & runner (testing_js.cpp) ----
  static JSModuleDef* create_testing_module(JSContext* ctx, const char* module_name);
  static int init_mod_testing(JSContext* ctx, JSModuleDef* m);
  static JSModuleDef* create_mock_module(JSContext* ctx, const char* module_name);
  static int init_mod_mock(JSContext* ctx, JSModuleDef* m);
  bool set_module_mock(std::string_view specifier, JSValueConst factory);
  void clear_module_mocks();
  TestRunSummary run_registered_tests();
  void clear_test_driver_state();
  [[nodiscard]] bool has_test_http_handler() const noexcept { return test_http_handler != 0; }
  [[nodiscard]] bool has_test_ws_handler() const noexcept { return test_ws_handler != 0; }
  void call_test_http_handler(uint64_t promise_id, const HttpRequest& req);
  void call_test_ws_handler(std::string_view method, uint64_t ws_id, const NativeValue& payload);

  static JSValue js_popover_component(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_focus_scope_component(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_if_component(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_each_component(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

  // ---- Virtualized List (list.cpp) ----
  static JSValue js_list_component(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  void reconcile_variable_data(ListState* st, JSValueConst new_data, uint32_t new_total);
  void reconcile_variable_list(ListState* st, JSValueConst data_val, uint32_t total, bool same_data);
  void refresh_sticky_indices(ListState* st, uint32_t total);
  void reconcile_sticky_header(ListState* st,
                               JSValueConst data_val,
                               uint32_t total,
                               double scroll_y,
                               bool same_data);
  void clear_sticky_header(ListState* st);
  bool sync_variable_list_layouts(const std::function<std::optional<Bounds>(NodeId)>& get_frame);
  void handle_variable_list_scroll(ListState* st, const ScrollMetrics& metrics);

  // ---- Native Animated API (animated.cpp) ----
  static JSValue js_anim_value_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_anim_value_stop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_anim_value_interpolate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_animated_value(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_animated_timing(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_animated_spring(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

  // ---- Web APIs & NativeRegistry bridge (web_api.cpp) ----
  static JSValue js_console_log(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
  static JSValue js_set_timer(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
  static JSValue js_clear_timer(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_clipboard_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_clipboard_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_selection_get_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_selection_copy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_selection_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_storage_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_storage_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_storage_remove(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_storage_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_storage_keys(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  void settle_promise_internal(uint64_t promise_id, const NativeAsyncResult& result);
  static JSValue js_native_sync_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_native_async_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_native_on(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  static JSValue js_native_unsub(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data);
  void remove_host_subscription(uint64_t sub_id);
  static int init_mod_registry(JSContext* ctx, JSModuleDef* m);
  // ---- Desktop OS bindings (desktop_js.cpp) ----
  void settle_desktop_promise_internal(uint64_t promise_id, const DesktopAsyncResult& result);
  JSValue dispatch_window_action_js(WindowAction action, int target_argc, JSValueConst* target_argv);
  static JSValue js_clipboard_write_image(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_clipboard_read_image(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_desktop_open_file_dialog(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_desktop_open_folder_dialog(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_desktop_save_file_dialog(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_desktop_open_external(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_desktop_notify(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_desktop_window_action_magic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
  static JSValue js_desktop_window_action(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static constexpr PopoverPlacement parse_popover_placement(std::string_view sv,
                                                            PopoverPlacement fallback) noexcept {
    if (sv == "bottom-start") return PopoverPlacement::BottomStart;
    if (sv == "bottom") return PopoverPlacement::Bottom;
    if (sv == "bottom-end") return PopoverPlacement::BottomEnd;
    if (sv == "top-start") return PopoverPlacement::TopStart;
    if (sv == "top") return PopoverPlacement::Top;
    if (sv == "top-end") return PopoverPlacement::TopEnd;
    if (sv == "right-start") return PopoverPlacement::RightStart;
    if (sv == "right") return PopoverPlacement::Right;
    if (sv == "right-end") return PopoverPlacement::RightEnd;
    if (sv == "left-start") return PopoverPlacement::LeftStart;
    if (sv == "left") return PopoverPlacement::Left;
    if (sv == "left-end") return PopoverPlacement::LeftEnd;
    return fallback;
  }

  static JSValue js_desktop_popup_menu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  static JSValue js_desktop_close_menu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
  void release_popup_menu(uint64_t menu_id);

  // ---- Streaming fetch API (fetch.cpp) ----
  struct FetchState;
  struct FetchStateDeleter {
    void operator()(FetchState* p) const noexcept;
  };
  std::unique_ptr<FetchState, FetchStateDeleter> fetch_state;

  void init_fetch_api(JSValueConst global);
  void shutdown_fetch_api();
  void fetch_headers_internal(uint64_t fetch_id, const HttpResponseHead& head);
  void fetch_chunk_internal(uint64_t fetch_id, std::span<const uint8_t> chunk);
  void fetch_end_internal(uint64_t fetch_id, std::string_view error);
  void settle_fetch_internal(uint64_t fetch_id, const HttpResponse& response);
  // ---- Lightweight Web standard globals (web_globals.cpp) ----
  struct WebGlobalsState;
  struct WebGlobalsDeleter {
    void operator()(WebGlobalsState* p) const noexcept;
  };
  std::unique_ptr<WebGlobalsState, WebGlobalsDeleter> web_globals;

  void init_web_globals(JSValueConst global);
  [[nodiscard]] bool is_abort_signal(JSValueConst val) const noexcept;
  [[nodiscard]] bool abort_signal_is_aborted(JSValueConst val) const noexcept;
  JSValue abort_signal_reason(JSValueConst val) const;
  uint64_t attach_abort_callback(JSValueConst val, std::function<void()> cb);
  void detach_abort_callback(JSValueConst val, uint64_t id);

  // ---- WebSocket global (websocket.cpp) ----
  struct WsOps;
  void init_websocket_global(JSValue global);
  void cleanup_websockets();
  JsEvalResult dispatch_ws_event_internal(const WsEvent& event);
  static void ws_finalizer(JSRuntime* rt, JSValue val);
};

}  // namespace cppsh
