#include "runtime_impl.hpp"

namespace cppsh {

void JsRuntime::Impl::destroy_js_value_nodes(JSValueConst val) {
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

void JsRuntime::Impl::destroy_node_subtree(NodeId id) {
  if (id == kInvalidNodeId || id == kRootNodeId) return;
  // Strictly idempotent: prevents double-destroy & double NodeId recycling when both
  // parent_children teardown and nested owner cleanup visit the same subtree.
  if (!is_node_alive(id)) return;
  bool was_overlay = has_node_tag(id) && get_node_tag(id) == Tag::Overlay;
  if (!modal_overlays.empty() || !active_focus_scopes.empty()) {
    on_subtree_detached(id);
  }
  focus_scopes.erase(id);
  overlay_pre_open_focus.erase(id);
  if (was_overlay && live_overlay_count > 0) {
    --live_overlay_count;
  }
  state_styles.erase(id);
  if (!node_test_ids.empty()) remove_node_test_id(id);
  clear_node_tag(id);

  release_handler(press_handlers, id);
  release_handler(change_text_handlers, id);
  release_handler(submit_handlers, id);
  release_handler(scroll_handlers, id);
  release_handler(dismiss_handlers, id);
  release_handler(close_handlers, id);
  release_handler(native_event_handlers, id);
  release_handler(paste_handlers, id);
  release_handler(bounds_change_handlers, id);
  release_handler(key_down_handlers, id);
  release_handler(key_up_handlers, id);
  release_handler(hover_in_handlers, id);
  release_handler(hover_out_handlers, id);
  release_handler(focus_handlers, id);
  release_handler(blur_handlers, id);
  release_handler(pointer_down_handlers, id);
  release_handler(pointer_move_handlers, id);
  release_handler(pointer_up_handlers, id);
  release_handler(context_menu_handlers, id);
  release_handler(file_drop_handlers, id);
  release_handler(selection_change_handlers, id);
  release_handler(input_selection_change_handlers, id);
  for (auto it = pointer_captures.begin(); it != pointer_captures.end();) {
    if (it->second == id) {
      ops.push_back(OpSetPointerCapture{id, it->first, false});
      it = pointer_captures.erase(it);
    } else {
      ++it;
    }
  }
  event_masks.erase(id);
  text_props.erase(id);
  selectable_props.erase(id);
  scroll_configs.erase(id);
  input_props.erase(id);
  image_props.erase(id);
  icon_props.erase(id);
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
    auto destroy_cloned_desc = [&](NodeId cid) {
      if (is_node_alive(cid)) {
        if (!node_test_ids.empty()) remove_node_test_id(cid);
        clear_node_tag(cid);
        if (cid < node_parents.size()) node_parents[cid] = kInvalidNodeId;
        if (cid < node_children.size()) node_children[cid].clear();
        ops.push_back(OpDestroyNode{cid});
        pending_free_node_ids.push_back(cid);
      }
    };
    if (blk.ids.empty()) {
      for (uint32_t i = blk.count; i-- > 1;) {
        destroy_cloned_desc(blk.base_id + i);
      }
    } else {
      for (size_t i = blk.ids.size(); i-- > 1;) {
        destroy_cloned_desc(blk.ids[i]);
      }
    }
  }
  if (primary_window_id == id) {
    primary_window_id = kInvalidNodeId;
  }
  if (focused_node == id) {
    focused_node = kInvalidNodeId;
    ops.push_back(OpSetFocus{kInvalidNodeId});
  }
  if (NodeId parent_id = get_node_parent(id); parent_id != kInvalidNodeId) {
    if (parent_id < node_children.size()) {
      std::erase(node_children[parent_id], id);
    }
    set_node_parent(id, kInvalidNodeId);
  }
  if (id < node_children.size()) {
    node_children[id].clear();
  }
  ops.push_back(OpAnimation{AnimOpUnbindNode{id}});
  ops.push_back(OpDestroyNode{id});
  pending_free_node_ids.push_back(id);
}


void JsRuntime::Impl::dispose_each_row(EachRow& row) {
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

// ---- Child insertion helpers ----
void JsRuntime::Impl::collect_value_nodes(JSValueConst val, std::vector<NodeId>& out) {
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
  set_text_fragment_alive(tid);
  ops.push_back(OpCreateText{tid, std::move(text)});
  out.push_back(tid);
}

NodeId JsRuntime::Impl::find_next_anchor(NodeId parent_id, size_t after_slot_index) const {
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

void JsRuntime::Impl::append_static_child(NodeId parent_id, JSValueConst child_val) {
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
    emit_insert_child(parent_id, nid, kInvalidNodeId);
  }
}

void JsRuntime::Impl::insert_dynamic_child(NodeId parent_id, JSValueConst accessor_val) {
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
          emit_remove_child(parent_id, old_id);
        }
      }

      if (slot.dynamic_text_node == kInvalidNodeId) {
        NodeId tid = alloc_node_id();
        set_text_fragment_alive(tid);
        slot.dynamic_text_node = tid;
        ops.push_back(OpCreateText{tid, std::move(text)});
        emit_insert_child(parent_id, tid, anchor);
        slot.dynamic_nodes = {tid};
      } else {
        ops.push_back(OpSetText{slot.dynamic_text_node, std::move(text)});
        if (slot.dynamic_nodes.size() != 1 || slot.dynamic_nodes[0] != slot.dynamic_text_node) {
          emit_insert_child(parent_id, slot.dynamic_text_node, anchor);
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
        emit_remove_child(parent_id, old_id);
      }
    }

    if (slot.dynamic_nodes != new_nodes) {
      for (NodeId nid : new_nodes) {
        emit_insert_child(parent_id, nid, anchor);
      }
      slot.dynamic_nodes = std::move(new_nodes);
    }
  });
}

std::string JsRuntime::Impl::resolve_asset_path(const std::string& raw) const {
  if (raw.empty()) return {};
  std::string_view sv(raw);
  while (!sv.empty() &&
         (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
    sv.remove_prefix(1);
  }
  auto starts_with_ci = [](std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
      unsigned char a = static_cast<unsigned char>(s[i]);
      unsigned char b = static_cast<unsigned char>(prefix[i]);
      if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
      if (a != b) return false;
    }
    return true;
  };
  // Preserve inline SVG markup and URI schemes as-is (never join against base_dir)
  if (starts_with_ci(sv, "<svg") || starts_with_ci(sv, "<?xml") ||
      starts_with_ci(sv, "data:") || starts_with_ci(sv, "file:") ||
      starts_with_ci(sv, "asset:") ||
      starts_with_ci(sv, "http://") || starts_with_ci(sv, "https://")) {
    return raw;
  }
  std::filesystem::path p(raw);
  if (p.is_absolute() || base_dir.empty()) {
    return raw;
  }
  if (base_dir.starts_with("asset://")) {
    std::string rel = (std::filesystem::path(base_dir.substr(8)) / p).lexically_normal().string();
    return "asset://" + rel;
  }
  return (std::filesystem::path(base_dir) / p).lexically_normal().string();
}

void JsRuntime::Impl::apply_prop(NodeId id, std::string_view key, JSValueConst val) {
  if (id != kRootNodeId && !has_node_tag(id)) return;

  if (key == "testID") {
    set_node_test_id(id, val);
    return;
  }

  if (key == "style") {
    std::vector<detail::DecodedAnimBinding> anim_bindings;
    Style style = detail::decode_style_value(ctx, val, atoms, &anim_bindings);
    bool focusable = style.view.focusable;
    set_node_style_focusable(id, focusable);
    ops.push_back(OpSetStyle{id, std::move(style)});
    for (const auto& ab : anim_bindings) {
      ops.push_back(OpAnimation{AnimOpBind{ab.anim_id, id, ab.prop, ab.range}});
    }
    if (focusable && (!modal_overlays.empty() || !active_focus_scopes.empty())) {
      check_provisional_modal_focus(id);
    }
    return;
  }

  if (key == "hoverStyle" || key == "activeStyle" || key == "focusStyle" ||
      key == "focusWithinStyle" || key == "focusVisibleStyle" || key == "disabledStyle") {
    bool present = JS_IsObject(val) && !JS_IsNull(val);
    auto& ss = state_styles[id];
    Style decoded = present ? detail::decode_style_value(ctx, val, atoms, nullptr) : Style{};
    if (key == "hoverStyle") {
      ss.hover = std::move(decoded);
      ss.has_hover = present;
    } else if (key == "activeStyle") {
      ss.active = std::move(decoded);
      ss.has_active = present;
    } else if (key == "focusStyle") {
      ss.focus = std::move(decoded);
      ss.has_focus = present;
    } else if (key == "focusWithinStyle") {
      ss.focus_within = std::move(decoded);
      ss.has_focus_within = present;
    } else if (key == "focusVisibleStyle") {
      ss.focus_visible = std::move(decoded);
      ss.has_focus_visible = present;
    } else {
      ss.disabled = std::move(decoded);
      ss.has_disabled = present;
    }
    if (!ss.has_hover && !ss.has_active && !ss.has_focus && !ss.has_focus_within &&
        !ss.has_focus_visible && !ss.has_disabled) {
      state_styles.erase(id);
      ops.push_back(OpSetStateStyles{id, nullptr});
    } else {
      ops.push_back(OpSetStateStyles{id, std::make_shared<const StateStyleSet>(ss)});
    }
    return;
  }

  if (key == "disabled") {
    ops.push_back(OpSetDisabled{id, JS_ToBool(ctx, val) > 0});
    return;
  }

  if (key == "tooltip") {
    std::optional<TooltipConfig> cfg;
    if (JS_IsString(val)) {
      std::string text = js_to_std_string(ctx, val);
      if (!text.empty()) {
        cfg = TooltipConfig{std::move(text), 500, PopoverPlacement::Top};
      }
    } else if (JS_IsObject(val) && !JS_IsNull(val)) {
      JSValue cv = JS_GetProperty(ctx, val, atoms.content);
      std::string text = JS_IsString(cv) ? js_to_std_string(ctx, cv) : std::string{};
      JS_FreeValue(ctx, cv);
      if (!text.empty()) {
        TooltipConfig tc;
        tc.content = std::move(text);
        JSValue dv = JS_GetProperty(ctx, val, atoms.delay);
        if (JS_IsNumber(dv)) {
          double d = 500.0;
          if (JS_ToFloat64(ctx, &d, dv) == 0 && std::isfinite(d)) {
            tc.delay_ms = static_cast<uint32_t>(std::clamp(d, 0.0, 10000.0));
          }
        }
        JS_FreeValue(ctx, dv);
        JSValue pv = JS_GetProperty(ctx, val, atoms.placement);
        if (JS_IsString(pv)) {
          tc.placement = parse_popover_placement(js_to_std_string(ctx, pv), PopoverPlacement::Top);
        }
        JS_FreeValue(ctx, pv);
        cfg = std::move(tc);
      }
    }
    ops.push_back(OpSetTooltip{id, std::move(cfg)});
    return;
  }

  if (key == "animateLayout") {
    LayoutAnimationConfig cfg;
    if (JS_IsBool(val)) {
      if (JS_ToBool(ctx, val) > 0) {
        cfg.duration_ms = 180.0f;
        cfg.easing = EasingKind::EaseOut;
      }
    } else if (JS_IsNumber(val)) {
      double d = 0.0;
      if (JS_ToFloat64(ctx, &d, val) == 0 && std::isfinite(d) && d > 0.0) {
        cfg.duration_ms = static_cast<float>(std::clamp(d, 0.0, 5000.0));
        cfg.easing = EasingKind::EaseOut;
      }
    } else if (JS_IsObject(val) && !JS_IsNull(val)) {
      cfg.duration_ms = 180.0f;
      cfg.easing = EasingKind::EaseOut;
      JSValue dv = JS_GetProperty(ctx, val, atoms.duration);
      if (JS_IsNumber(dv)) {
        double d = 180.0;
        if (JS_ToFloat64(ctx, &d, dv) == 0 && std::isfinite(d)) {
          cfg.duration_ms = static_cast<float>(std::clamp(d, 0.0, 5000.0));
        }
      }
      JS_FreeValue(ctx, dv);
      JSValue ev = JS_GetProperty(ctx, val, atoms.easing);
      if (JS_IsString(ev)) {
        std::string e = js_to_std_string(ctx, ev);
        if (e == "linear") cfg.easing = EasingKind::Linear;
        else if (e == "ease-in" || e == "easeIn") cfg.easing = EasingKind::EaseIn;
        else if (e == "ease-in-out" || e == "easeInOut") cfg.easing = EasingKind::EaseInOut;
        else cfg.easing = EasingKind::EaseOut;
      }
      JS_FreeValue(ctx, ev);
    }
    ops.push_back(OpSetLayoutAnimation{id, cfg});
    return;
  }

  if (auto fsit = focus_scopes.find(id); fsit != focus_scopes.end()) {
    if (key == "trapped") {
      bool next = (JS_IsUndefined(val) || JS_IsNull(val)) ? true : (JS_ToBool(ctx, val) > 0);
      if (fsit->second.trapped != next) {
        fsit->second.trapped = next;
        if (is_attached_to_root(id)) {
          if (next) activate_focus_scope(id);
          else deactivate_focus_scope(id);
        }
      }
      return;
    }
    if (key == "restoreFocus") {
      fsit->second.restore_focus =
          (JS_IsUndefined(val) || JS_IsNull(val)) ? true : (JS_ToBool(ctx, val) > 0);
      return;
    }
    if (key == "autoFocus") {
      fsit->second.auto_focus =
          (JS_IsUndefined(val) || JS_IsNull(val)) ? true : (JS_ToBool(ctx, val) > 0);
      return;
    }
  }

  if (key == "onSelectionChange") {
    bool is_fn = JS_IsFunction(ctx, val);
    Tag t = get_node_tag(id);
    if (t == Tag::Input) {
      if (is_fn) {
        auto it = input_selection_change_handlers.find(id);
        if (it != input_selection_change_handlers.end()) set_retained(it->second, val);
        else input_selection_change_handlers[id] = retain(val);
      } else {
        release_handler(input_selection_change_handlers, id);
      }
      auto& ip = input_props[id];
      if (ip.has_on_selection_change != is_fn) {
        ip.has_on_selection_change = is_fn;
        ops.push_back(OpSetInputProps{id, ip});
      }
      return;
    }
    if (is_fn) {
      auto it = selection_change_handlers.find(id);
      if (it != selection_change_handlers.end()) set_retained(it->second, val);
      else selection_change_handlers[id] = retain(val);
    } else {
      release_handler(selection_change_handlers, id);
    }
    if (t == Tag::Selectable) {
      auto& sp = selectable_props[id];
      if (sp.has_on_selection_change != is_fn) {
        sp.has_on_selection_change = is_fn;
        ops.push_back(OpSetSelectableProps{id, sp});
      }
    } else if (t == Tag::Text) {
      auto& tp = text_props[id];
      if (tp.has_on_selection_change != is_fn) {
        tp.has_on_selection_change = is_fn;
        ops.push_back(OpSetTextProps{id, tp});
      }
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
        if (JS_IsException(r)) report_error(format_js_exception(ctx));
        JS_FreeValue(ctx, r);
      } else {
        JSValue r = JS_Call(ctx, val, JS_UNDEFINED, 1, &node_js);
        if (JS_IsException(r)) report_error(format_js_exception(ctx));
        JS_FreeValue(ctx, r);
      }
      JS_FreeValue(ctx, set_fn);
    } else if (JS_IsObject(val) && !JS_IsNull(val)) {
      // Support object ref ({ current: null })
      JS_SetPropertyStr(ctx, val, "current", JS_DupValue(ctx, node_js));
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
  if (key == "onKeyUp") {
    set_event_handler(key_up_handlers, id, EventMask::kKeyUp, val);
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
    if (!modal_overlays.empty() && is_tab_focusable(id)) {
      check_provisional_modal_focus(id);
    }
    return;
  }
  if (key == "onBlur") {
    set_event_handler(blur_handlers, id, EventMask::kBlur, val);
    if (!modal_overlays.empty() && is_tab_focusable(id)) {
      check_provisional_modal_focus(id);
    }
    return;
  }
  if (key == "onPointerDown") {
    set_event_handler(pointer_down_handlers, id, EventMask::kPointerDown, val);
    return;
  }
  if (key == "onPointerMove") {
    set_event_handler(pointer_move_handlers, id, EventMask::kPointerMove, val);
    return;
  }
  if (key == "onPointerUp") {
    set_event_handler(pointer_up_handlers, id, EventMask::kPointerUp, val);
    return;
  }
  if (key == "onContextMenu") {
    set_event_handler(context_menu_handlers, id, EventMask::kContextMenu, val);
    return;
  }
  if (key == "onFileDrop") {
    set_event_handler(file_drop_handlers, id, EventMask::kFileDrop, val);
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

  if (tag == Tag::Text) {
    auto& tp = text_props[id];
    bool changed = false;
    if (key == "numberOfLines") {
      int32_t n = 0;
      if (JS_IsNumber(val) && JS_ToInt32(ctx, &n, val) == 0) {
        n = std::max<int32_t>(0, n);
      }
      if (tp.number_of_lines != n) {
        tp.number_of_lines = n;
        changed = true;
      }
    } else if (key == "ellipsizeMode") {
      EllipsizeMode m = EllipsizeMode::Tail;
      if (JS_IsString(val)) {
        std::string s = js_to_std_string(ctx, val);
        if (s == "tail") m = EllipsizeMode::Tail;
        else if (s == "middle") m = EllipsizeMode::Middle;
        else if (s == "start") m = EllipsizeMode::Start;
        else if (s == "clip") m = EllipsizeMode::Clip;
      }
      if (tp.ellipsize_mode != m) {
        tp.ellipsize_mode = m;
        changed = true;
      }
    } else if (key == "selectable") {
      std::optional<bool> sel;
      if (!JS_IsUndefined(val) && !JS_IsNull(val)) {
        sel = (JS_ToBool(ctx, val) > 0);
      }
      if (tp.selectable != sel) {
        tp.selectable = sel;
        changed = true;
      }
    } else if (key == "selectionColor") {
      std::optional<Color> sc;
      if (JS_IsString(val)) {
        sc = Color::parse(js_to_std_string(ctx, val));
      }
      if (tp.selection_color != sc) {
        tp.selection_color = sc;
        changed = true;
      }
    }
    if (changed) ops.push_back(OpSetTextProps{id, tp});
    return;
  }

  if (tag == Tag::Selectable) {
    auto& sp = selectable_props[id];
    bool changed = false;
    if (key == "enabled" || key == "selectable") {
      bool en = (JS_IsUndefined(val) || JS_IsNull(val)) ? true : (JS_ToBool(ctx, val) > 0);
      if (sp.enabled != en) {
        sp.enabled = en;
        changed = true;
      }
    } else if (key == "selectionColor") {
      std::optional<Color> sc;
      if (JS_IsString(val)) {
        sc = Color::parse(js_to_std_string(ctx, val));
      }
      if (sp.selection_color != sc) {
        sp.selection_color = sc;
        changed = true;
      }
    }
    if (changed) ops.push_back(OpSetSelectableProps{id, sp});
    return;
  }

  if (tag == Tag::Scroll) {
    auto& cfg = scroll_configs[id];
    if (key == "horizontal") {
      cfg.horizontal = JS_ToBool(ctx, val) > 0;
      ops.push_back(OpSetScrollConfig{id, cfg});
    } else if (key == "showsIndicator") {
      cfg.shows_indicator = JS_ToBool(ctx, val) > 0;
      ops.push_back(OpSetScrollConfig{id, cfg});
    } else if (key == "smoothWheel") {
      cfg.smooth_wheel = JS_ToBool(ctx, val) > 0;
      ops.push_back(OpSetScrollConfig{id, cfg});
    }
    return;
  }

  if (tag == Tag::Input) {
    auto& ip = input_props[id];
    bool changed = false;
    if (key == "onPaste") {
      set_event_handler(paste_handlers, id, EventMask::kPaste, val);
      bool has = JS_IsFunction(ctx, val);
      if (ip.has_on_paste != has) {
        ip.has_on_paste = has;
        changed = true;
      }
    } else if (key == "value") {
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
    } else if (key == "multiline") {
      ip.multiline = JS_ToBool(ctx, val) > 0;
      changed = true;
    } else if (key == "autoGrow") {
      ip.auto_grow = (JS_IsUndefined(val) || JS_IsNull(val)) ? true : (JS_ToBool(ctx, val) > 0);
      changed = true;
    } else if (key == "maxHeight") {
      if (JS_IsNull(val) || JS_IsUndefined(val)) {
        if (ip.max_height.has_value()) {
          ip.max_height.reset();
          changed = true;
        }
      } else if (JS_IsNumber(val)) {
        double mh = 0.0;
        if (JS_ToFloat64(ctx, &mh, val) == 0 && std::isfinite(mh) && mh > 0.0) {
          ip.max_height = static_cast<Points>(mh);
          changed = true;
        }
      }
    } else if (key == "placeholderTextColor" && JS_IsString(val)) {
      if (auto c = Color::parse(js_to_std_string(ctx, val))) {
        ip.placeholder_color = *c;
        changed = true;
      }
    } else if (key == "selectionColor" && JS_IsString(val)) {
      if (auto c = Color::parse(js_to_std_string(ctx, val))) {
        ip.selection_color = *c;
        changed = true;
      }
    } else if (key == "caretColor") {
      if (JS_IsNull(val) || JS_IsUndefined(val)) {
        if (ip.caret_color.has_value()) {
          ip.caret_color.reset();
          changed = true;
        }
      } else if (JS_IsString(val)) {
        if (auto c = Color::parse(js_to_std_string(ctx, val))) {
          ip.caret_color = *c;
          changed = true;
        }
      }
    } else if (key == "highlights") {
      std::vector<InputHighlight> parsed;
      if (JS_IsArray(val)) {
        JSValue lv = JS_GetProperty(ctx, val, atoms.length);
        uint32_t len = 0;
        JS_ToUint32(ctx, &len, lv);
        JS_FreeValue(ctx, lv);
        parsed.reserve(len);
        for (uint32_t i = 0; i < len; ++i) {
          JSValue item = JS_GetPropertyUint32(ctx, val, i);
          if (JS_IsObject(item) && !JS_IsNull(item)) {
            InputHighlight h;
            JSValue sv = JS_GetProperty(ctx, item, atoms.start);
            JSValue ev = JS_GetProperty(ctx, item, atoms.end);
            uint32_t st_i = 0, en_i = 0;
            bool ok_s = JS_IsNumber(sv) && (JS_ToUint32(ctx, &st_i, sv) == 0);
            bool ok_e = JS_IsNumber(ev) && (JS_ToUint32(ctx, &en_i, ev) == 0);
            JS_FreeValue(ctx, sv);
            JS_FreeValue(ctx, ev);
            if (ok_s && ok_e && en_i > st_i) {
              h.start = st_i;
              h.end = en_i;
              JSValue cv = JS_GetProperty(ctx, item, atoms.color);
              if (JS_IsString(cv)) h.color = Color::parse(js_to_std_string(ctx, cv));
              JS_FreeValue(ctx, cv);
              JSValue bgv = JS_GetProperty(ctx, item, atoms.backgroundColor);
              if (JS_IsString(bgv)) h.background_color = Color::parse(js_to_std_string(ctx, bgv));
              JS_FreeValue(ctx, bgv);
              JSValue fwv = JS_GetProperty(ctx, item, atoms.fontWeight);
              if (JS_IsString(fwv)) {
                std::string fw = js_to_std_string(ctx, fwv);
                if (fw == "bold" || fw == "700") h.font_weight = FontWeight::Bold;
                else if (fw == "600" || fw == "semibold") h.font_weight = FontWeight::SemiBold;
                else if (fw == "500" || fw == "medium") h.font_weight = FontWeight::Medium;
                else if (fw == "normal" || fw == "400") h.font_weight = FontWeight::Normal;
              } else if (JS_IsNumber(fwv)) {
                double f = 400.0;
                if (JS_ToFloat64(ctx, &f, fwv) == 0) {
                  if (f >= 700.0) h.font_weight = FontWeight::Bold;
                  else if (f >= 600.0) h.font_weight = FontWeight::SemiBold;
                  else if (f >= 500.0) h.font_weight = FontWeight::Medium;
                  else h.font_weight = FontWeight::Normal;
                }
              }
              JS_FreeValue(ctx, fwv);
              JSValue uv = JS_GetProperty(ctx, item, atoms.underline);
              if (!JS_IsUndefined(uv)) h.underline = (JS_ToBool(ctx, uv) > 0);
              JS_FreeValue(ctx, uv);
              JSValue brv = JS_GetProperty(ctx, item, atoms.borderRadius);
              if (JS_IsNumber(brv)) {
                double r = 0.0;
                if (JS_ToFloat64(ctx, &r, brv) == 0 && std::isfinite(r) && r > 0.0) {
                  h.border_radius = static_cast<Points>(r);
                }
              }
              JS_FreeValue(ctx, brv);
              JSValue pxv = JS_GetProperty(ctx, item, atoms.paddingHorizontal);
              if (JS_IsNumber(pxv)) {
                double px = 0.0;
                if (JS_ToFloat64(ctx, &px, pxv) == 0 && std::isfinite(px) && px > 0.0) {
                  h.padding_x = static_cast<Points>(px);
                }
              }
              JS_FreeValue(ctx, pxv);
              parsed.push_back(std::move(h));
            }
          }
          JS_FreeValue(ctx, item);
        }
      }
      if (ip.highlights != parsed) {
        ip.highlights = std::move(parsed);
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
    } else if (key == "tintColor") {
      if (JS_IsNull(val) || JS_IsUndefined(val)) {
        if (img.tint_color.has_value()) {
          img.tint_color.reset();
          changed = true;
        }
      } else if (JS_IsString(val)) {
        if (auto c = Color::parse(js_to_std_string(ctx, val))) {
          img.tint_color = *c;
          changed = true;
        }
      }
    }
    if (changed) ops.push_back(OpSetImageProps{id, img});
    return;
  }

  if (tag == Tag::Icon) {
    auto& ic = icon_props[id];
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
      ic.source = resolve_asset_path(raw);
      changed = true;
    } else if (key == "svg") {
      ic.source = (JS_IsNull(val) || JS_IsUndefined(val)) ? "" : js_to_std_string(ctx, val);
      changed = true;
    } else if (key == "size" && JS_IsNumber(val)) {
      double sz = 0.0;
      if (JS_ToFloat64(ctx, &sz, val) == 0 && std::isfinite(sz) && sz > 0.0) {
        ic.size = static_cast<Points>(sz);
        changed = true;
      }
    } else if (key == "resizeMode" && JS_IsString(val)) {
      std::string m = js_to_std_string(ctx, val);
      if (m == "cover") ic.resize_mode = ResizeMode::Cover;
      else if (m == "contain") ic.resize_mode = ResizeMode::Contain;
      else if (m == "stretch") ic.resize_mode = ResizeMode::Stretch;
      else if (m == "center") ic.resize_mode = ResizeMode::Center;
      changed = true;
    } else if (key == "color" || key == "tintColor") {
      if (JS_IsNull(val) || JS_IsUndefined(val)) {
        if (ic.tint_color.has_value()) {
          ic.tint_color.reset();
          changed = true;
        }
      } else if (JS_IsString(val)) {
        if (auto c = Color::parse(js_to_std_string(ctx, val))) {
          ic.tint_color = *c;
          changed = true;
        }
      }
    }
    if (changed) ops.push_back(OpSetIconProps{id, ic});
    return;
  }

  if (tag == Tag::Overlay) {
    auto& ov = overlay_props[id];
    bool prev_modal = ov.modal;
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
    } else if (key == "anchor") {
      NodeId aid = unwrap_node(val);
      if (ov.anchor != aid) {
        ov.anchor = aid;
        changed = true;
      }
    } else if (key == "placement" && JS_IsString(val)) {
      const std::string sv = js_to_std_string(ctx, val);
      PopoverPlacement p = parse_popover_placement(sv, ov.placement);
      if (ov.placement != p) {
        ov.placement = p;
        changed = true;
      }
    } else if (key == "offset" && JS_IsNumber(val)) {
      double off = 0.0;
      if (JS_ToFloat64(ctx, &off, val) == 0 && std::isfinite(off)) {
        ov.offset = static_cast<float>(off);
        changed = true;
      }
    } else if (key == "viewportMargin" && JS_IsNumber(val)) {
      double m = 0.0;
      if (JS_ToFloat64(ctx, &m, val) == 0 && std::isfinite(m)) {
        ov.viewport_margin = static_cast<float>(m);
        changed = true;
      }
    }
    if (changed) ops.push_back(OpSetOverlayProps{id, ov});
    if (prev_modal != ov.modal && is_attached_to_root(id)) {
      if (ov.modal) {
        std::erase(nonmodal_overlays, id);
        activate_modal_overlay(id);
      } else {
        deactivate_modal_overlay(id);
        if (std::find(nonmodal_overlays.begin(), nonmodal_overlays.end(), id) ==
            nonmodal_overlays.end()) {
          nonmodal_overlays.push_back(id);
        }
      }
    }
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
    } else if (key == "x") {
      if (JS_IsNull(val) || JS_IsUndefined(val)) {
        if (wp.x.has_value()) {
          wp.x.reset();
          changed = true;
        }
      } else if (JS_IsNumber(val)) {
        double x = 0;
        if (JS_ToFloat64(ctx, &x, val) == 0 && std::isfinite(x)) {
          wp.x = static_cast<float>(x);
          changed = true;
        }
      }
    } else if (key == "y") {
      if (JS_IsNull(val) || JS_IsUndefined(val)) {
        if (wp.y.has_value()) {
          wp.y.reset();
          changed = true;
        }
      } else if (JS_IsNumber(val)) {
        double y = 0;
        if (JS_ToFloat64(ctx, &y, val) == 0 && std::isfinite(y)) {
          wp.y = static_cast<float>(y);
          changed = true;
        }
      }
    } else if (key == "onBoundsChange") {
      set_event_handler(bounds_change_handlers, id, EventMask::kBoundsChange, val);
      bool has = JS_IsFunction(ctx, val);
      if (wp.has_on_bounds_change != has) {
        wp.has_on_bounds_change = has;
        changed = true;
      }
    } else if (key == "decorated") {
      wp.decorated = JS_ToBool(ctx, val) > 0;
      changed = true;
    } else if (key == "resizable") {
      wp.resizable = JS_ToBool(ctx, val) > 0;
      changed = true;
    } else if (key == "maximized") {
      if (JS_IsUndefined(val) || JS_IsNull(val)) {
        wp.maximized.reset();
      } else {
        wp.maximized = JS_ToBool(ctx, val) > 0;
      }
      changed = true;
    } else if (key == "fullscreen") {
      if (JS_IsUndefined(val) || JS_IsNull(val)) {
        wp.fullscreen.reset();
      } else {
        wp.fullscreen = JS_ToBool(ctx, val) > 0;
      }
      changed = true;
    } else if (key == "customTitlebar") {
      wp.titlebar_style = (JS_ToBool(ctx, val) > 0) ? TitlebarStyle::Custom : TitlebarStyle::Default;
      changed = true;
    } else if (key == "titlebarStyle" && JS_IsString(val)) {
      std::string s = js_to_std_string(ctx, val);
      if (s == "custom") wp.titlebar_style = TitlebarStyle::Custom;
      else if (s == "hidden") wp.titlebar_style = TitlebarStyle::Hidden;
      else wp.titlebar_style = TitlebarStyle::Default;
      changed = true;
    } else if (key == "titlebarHeight" && JS_IsNumber(val)) {
      double h = 0;
      JS_ToFloat64(ctx, &h, val);
      wp.titlebar_height = std::max(0.0f, static_cast<float>(h));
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

// ---- cppsh:rt native renderer bindings ----
JSValue JsRuntime::Impl::js_rt_element(JSContext* ctx,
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
  if (tag == Tag::Overlay) {
    ++self->live_overlay_count;
    self->overlay_pre_open_focus[id] = self->focused_node;
  }
  if (tag == Tag::Window) {
    auto& wp = self->window_props[id];
    wp.is_primary = !self->has_primary_window;
    self->has_primary_window = true;
    if (wp.is_primary) self->primary_window_id = id;
    self->ops.push_back(OpSetWindowProps{id, wp});
  }
  return self->wrap_node(id);
}

JSValue JsRuntime::Impl::js_rt_text(JSContext* ctx,
                          JSValueConst /*this_val*/,
                          int argc,
                          JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  std::string str = (argc > 0) ? js_to_std_string(ctx, argv[0]) : std::string{};
  NodeId id = self->alloc_node_id();
  self->set_text_fragment_alive(id);
  self->ops.push_back(OpCreateText{id, std::move(str)});
  return self->wrap_node(id);
}

// Pre-decode static subtree blueprint `[tag, styleOrNull, ...children]` once into TemplateDef.
bool JsRuntime::Impl::compile_template_node(JSValueConst spec, int32_t parent_idx, TemplateDef& out) {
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

JSValue JsRuntime::Impl::js_rt_template(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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

JSValue JsRuntime::Impl::js_rt_clone(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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
    if (op.base_id + n > self->node_parents.size()) {
      self->node_parents.resize(op.base_id + n, kInvalidNodeId);
    }
    if (op.base_id + n > self->node_children.size()) {
      self->node_children.resize(op.base_id + n);
    }
    for (size_t i = 0; i < n; ++i) {
      const auto& def = tmpl->nodes[i];
      NodeId nid = op.base_id + static_cast<NodeId>(i);
      if (!def.is_text_fragment) {
        self->node_tags[nid] = static_cast<uint8_t>(def.tag);
        if (def.has_style && def.style.view.focusable) {
          self->set_node_style_focusable(nid, true);
        }
      } else {
        self->node_tags[nid] = kTextFragmentTag;
      }
      if (def.parent_index >= 0) {
        NodeId pid = op.base_id + static_cast<NodeId>(def.parent_index);
        self->node_parents[nid] = pid;
        if (!def.is_text_fragment) {
          self->node_children[pid].push_back(nid);
        }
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
      NodeId nid = op.ids[i];
      if (!def.is_text_fragment) {
        self->set_node_tag(nid, def.tag);
        if (def.has_style && def.style.view.focusable) {
          self->set_node_style_focusable(nid, true);
        }
      } else {
        self->set_text_fragment_alive(nid);
      }
      if (def.parent_index >= 0) {
        NodeId pid = op.ids[static_cast<size_t>(def.parent_index)];
        self->set_node_parent(nid, pid);
        if (!def.is_text_fragment) {
          if (pid >= self->node_children.size()) {
            self->node_children.resize(static_cast<size_t>(pid) + 1);
          }
          self->node_children[pid].push_back(nid);
        }
      }
    }
    if (n > 1) {
      self->cloned_blocks.emplace(root_id, ClonedBlock{kInvalidNodeId, 0, op.ids});
    }
  }

  self->ops.push_back(std::move(op));
  return self->wrap_node(root_id);
}

JSValue JsRuntime::Impl::js_rt_spread(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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

JSValue JsRuntime::Impl::js_rt_merge(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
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

JSValue JsRuntime::Impl::js_rt_append(JSContext* ctx,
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

JSValue JsRuntime::Impl::js_rt_insert(JSContext* ctx,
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

JSValue JsRuntime::Impl::js_rt_prop(JSContext* ctx,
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

JSValue JsRuntime::Impl::js_rt_bind_prop(JSContext* ctx,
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

JSValue JsRuntime::Impl::js_rt_component(JSContext* ctx,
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

JSValue JsRuntime::Impl::js_rt_cond(JSContext* ctx,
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

JSValue JsRuntime::Impl::js_rt_each(JSContext* ctx,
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
JSValue JsRuntime::Impl::js_host_component(JSContext* ctx,
                                 JSValueConst /*this_val*/,
                                 int argc,
                                 JSValueConst* argv,
                                 int magic) {
  auto* self = from_ctx(ctx);
  Tag tag = static_cast<Tag>(magic);
  NodeId id = self->alloc_node_id();
  self->set_node_tag(id, tag);
  self->ops.push_back(OpCreateElement{id, tag});

  if (tag == Tag::Overlay) {
    ++self->live_overlay_count;
    self->overlay_pre_open_focus[id] = self->focused_node;
  }

  if (tag == Tag::Window) {
    auto& wp = self->window_props[id];
    wp.is_primary = !self->has_primary_window;
    self->has_primary_window = true;
    if (wp.is_primary) self->primary_window_id = id;
    self->ops.push_back(OpSetWindowProps{id, wp});
  }

  JSValue deferred_ref = JS_UNDEFINED;
  bool has_deferred_ref = false;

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
            if (key == "ref") {
              JS_FreeValue(ctx, deferred_ref);
              deferred_ref = JS_DupValue(ctx, desc.value);
              has_deferred_ref = true;
            } else if (tag == Tag::Window && key == "children" && JS_IsFunction(ctx, desc.value)) {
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
  if (has_deferred_ref) {
    self->apply_prop(id, "ref", deferred_ref);
    JS_FreeValue(ctx, deferred_ref);
  }
  return self->wrap_node(id);
}

JSValue JsRuntime::Impl::js_popover_component(JSContext* ctx,
                                              JSValueConst /*this_val*/,
                                              int argc,
                                              JSValueConst* argv) {
  JSValue props = JS_NewObject(ctx);
  // Set Popover defaults before copying caller props so caller overrides (e.g. dismissOnOutsidePress: false) win.
  JS_DefinePropertyValueStr(ctx, props, "dismissOnOutsidePress", JS_TRUE, JS_PROP_C_W_E);
  JS_DefinePropertyValueStr(ctx, props, "backdropColor", JS_NewString(ctx, "transparent"), JS_PROP_C_W_E);
  if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
    JSPropertyEnum* props_enum = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(
            ctx, &props_enum, &count, argv[0], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
      for (uint32_t i = 0; i < count; ++i) {
        JSPropertyDescriptor desc;
        if (JS_GetOwnProperty(ctx, &desc, argv[0], props_enum[i].atom) > 0) {
          // Delete any pre-populated default so DefinePropertyGetSet / DefinePropertyValue succeeds cleanly.
          JS_DeleteProperty(ctx, props, props_enum[i].atom, 0);
          if (JS_IsFunction(ctx, desc.getter) || JS_IsFunction(ctx, desc.setter)) {
            JS_DefinePropertyGetSet(
                ctx, props, props_enum[i].atom, desc.getter, desc.setter, desc.flags);
            JS_FreeValue(ctx, desc.value);
          } else {
            JS_DefinePropertyValue(ctx, props, props_enum[i].atom, desc.value, desc.flags);
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
          }
        }
        JS_FreeAtom(ctx, props_enum[i].atom);
      }
      js_free(ctx, props_enum);
    }
  }
  // <Popover> is always non-modal.
  JS_SetPropertyStr(ctx, props, "modal", JS_FALSE);
  JSValue res = js_host_component(ctx, JS_UNDEFINED, 1, &props, static_cast<int>(Tag::Overlay));
  JS_FreeValue(ctx, props);
  return res;
}

JSValue JsRuntime::Impl::js_focus_scope_component(JSContext* ctx,
                                                  JSValueConst /*this_val*/,
                                                  int argc,
                                                  JSValueConst* argv) {
  auto* self = from_ctx(ctx);
  NodeId id = self->alloc_node_id();
  self->set_node_tag(id, Tag::View);
  self->ops.push_back(OpCreateElement{id, Tag::View});
  self->focus_scopes[id] = FocusScopeEntry{id, true, true, true, false, false, kInvalidNodeId};

  if (argc >= 1 && JS_IsObject(argv[0]) && !JS_IsNull(argv[0])) {
    JSValue props_obj = argv[0];
    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    JSValue deferred_ref = JS_UNDEFINED;
    bool has_deferred_ref = false;
    if (JS_GetOwnPropertyNames(
            ctx, &props, &count, props_obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
      for (uint32_t i = 0; i < count; ++i) {
        JSAtom atom = props[i].atom;
        const char* kstr = JS_AtomToCString(ctx, atom);
        std::string key = kstr ? kstr : "";
        if (kstr) JS_FreeCString(ctx, kstr);

        JSPropertyDescriptor desc{};
        if (JS_GetOwnProperty(ctx, &desc, props_obj, atom) > 0) {
          if ((desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, desc.getter)) {
            if (key == "children") {
              self->insert_dynamic_child(id, desc.getter);
            } else {
              uint32_t getter_h = self->retain(desc.getter);
              self->graph.on_cleanup([self, getter_h]() mutable { self->release(getter_h); });
              self->graph.create_effect([self, id, key, getter_h]() {
                JSValueConst fn = self->get_retained(getter_h);
                if (!JS_IsFunction(self->ctx, fn)) return;
                JSValue v = JS_Call(self->ctx, fn, JS_UNDEFINED, 0, nullptr);
                if (JS_IsException(v)) {
                  self->report_error(format_js_exception(self->ctx));
                  JS_FreeValue(self->ctx, v);
                  return;
                }
                self->apply_prop(id, key, v);
                JS_FreeValue(self->ctx, v);
              });
            }
          } else {
            if (key == "ref") {
              deferred_ref = JS_DupValue(ctx, desc.value);
              has_deferred_ref = true;
            } else {
              self->apply_prop(id, key, desc.value);
            }
          }
          JS_FreeValue(ctx, desc.value);
          JS_FreeValue(ctx, desc.getter);
          JS_FreeValue(ctx, desc.setter);
        }
        JS_FreeAtom(ctx, atom);
      }
      js_free(ctx, props);
    }
    if (has_deferred_ref) {
      self->apply_prop(id, "ref", deferred_ref);
      JS_FreeValue(ctx, deferred_ref);
    }
  }

  return self->wrap_node(id);
}

JSValue JsRuntime::Impl::js_if_component(JSContext* ctx,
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

JSValue JsRuntime::Impl::js_each_component(JSContext* ctx,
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

}  // namespace cppsh
