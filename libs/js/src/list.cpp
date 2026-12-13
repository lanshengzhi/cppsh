#include "runtime_impl.hpp"

namespace cppsh {

namespace {

std::string compute_list_item_identity(JSContext* ctx,
                                       JSValueConst key_fn,
                                       JSValueConst item,
                                       uint32_t idx) {
  if (JS_IsFunction(ctx, key_fn)) {
    JSValue idx_v = JS_NewUint32(ctx, idx);
    JSValue args[2] = {item, idx_v};
    JSValue k = JS_Call(ctx, key_fn, JS_UNDEFINED, 2, args);
    JS_FreeValue(ctx, idx_v);
    if (!JS_IsException(k)) {
      std::string out = "K:" + js_to_std_string(ctx, k);
      JS_FreeValue(ctx, k);
      return out;
    }
    JSValue exc = JS_GetException(ctx);
    JS_FreeValue(ctx, exc);
  }
  if (JS_IsObject(item)) {
    char buf[32];
    std::snprintf(buf,
                  sizeof(buf),
                  "O:%zx",
                  static_cast<size_t>(reinterpret_cast<uintptr_t>(JS_VALUE_GET_PTR(item))));
    return std::string(buf);
  }
  if (JS_IsString(item)) {
    return "S:" + js_to_std_string(ctx, item);
  }
  if (JS_IsNumber(item)) {
    double v = 0.0;
    JS_ToFloat64(ctx, &v, item);
    uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v));
    std::memcpy(&bits, &v, sizeof(bits));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "N:%llx", static_cast<unsigned long long>(bits));
    return std::string(buf);
  }
  return "U:" + std::to_string(idx);
}

}  // namespace

void JsRuntime::Impl::reconcile_variable_data(ListState* st,
                                              JSValueConst new_data,
                                              uint32_t new_total) {
  const double est = static_cast<double>(st->estimated_item_height);
  const size_t old_total = st->heights.size();

  if (st->last_total == UINT32_MAX || old_total == 0) {
    st->heights.rebuild(std::vector<double>(new_total, est));
    st->measured_flags.assign(new_total, 0);
    return;
  }

  if (new_total == 0) {
    st->heights.clear();
    st->measured_flags.clear();
    if (st->current_scroll_y > 0.01) {
      st->current_scroll_y = 0.0;
      st->need_emit_scroll_offset = true;
    }
    return;
  }

  const size_t anchor_idx =
      std::min(st->heights.find_index_for_offset(st->current_scroll_y), old_total - 1);
  const double anchor_old_offset = st->heights.prefix_sum(anchor_idx);
  const double anchor_sub_offset = st->current_scroll_y - anchor_old_offset;
  const bool should_anchor = (!st->pinned_to_bottom) && (st->current_scroll_y > 0.5);

  JSValueConst prev_data = get_retained(st->last_data_handle);
  JSValueConst key_fn = get_retained(st->key_fn_handle);
  const bool has_prev_array = JS_IsArray(prev_data) && JS_IsArray(new_data);

  auto same_identity_at = [&](size_t old_i, size_t new_i) -> bool {
    if (!has_prev_array || old_i >= old_total || new_i >= new_total) return false;
    JSValue ov = JS_GetPropertyUint32(ctx, prev_data, static_cast<uint32_t>(old_i));
    JSValue nv = JS_GetPropertyUint32(ctx, new_data, static_cast<uint32_t>(new_i));
    bool match = false;
    if (JS_IsFunction(ctx, key_fn)) {
      match = (compute_list_item_identity(ctx, key_fn, ov, static_cast<uint32_t>(old_i)) ==
               compute_list_item_identity(ctx, key_fn, nv, static_cast<uint32_t>(new_i)));
    } else {
      match = js_strict_equal(ctx, ov, nv);
    }
    JS_FreeValue(ctx, ov);
    JS_FreeValue(ctx, nv);
    return match;
  };

  // O(k log N) fast path for pure tail appends and in-place tail streaming updates.
  if (has_prev_array && new_total >= old_total) {
    bool tail_probe_ok = (new_total > old_total)
                             ? same_identity_at(old_total - 1, old_total - 1)
                             : (old_total < 2 || same_identity_at(old_total - 2, old_total - 2));
    if (same_identity_at(0, 0) && same_identity_at(anchor_idx, anchor_idx) && tail_probe_ok) {
      for (size_t i = old_total; i < new_total; ++i) {
        st->heights.push_back(est);
        st->measured_flags.push_back(0);
      }
      return;
    }
  }

  // General O(N) reconciliation: common prefix + common suffix + middle identity map.
  std::vector<std::string> old_keys(old_total);
  std::vector<std::string> new_keys(new_total);
  if (has_prev_array) {
    for (size_t i = 0; i < old_total; ++i) {
      JSValue v = JS_GetPropertyUint32(ctx, prev_data, static_cast<uint32_t>(i));
      old_keys[i] = compute_list_item_identity(ctx, key_fn, v, static_cast<uint32_t>(i));
      JS_FreeValue(ctx, v);
    }
    for (size_t i = 0; i < new_total; ++i) {
      JSValue v = JS_GetPropertyUint32(ctx, new_data, static_cast<uint32_t>(i));
      new_keys[i] = compute_list_item_identity(ctx, key_fn, v, static_cast<uint32_t>(i));
      JS_FreeValue(ctx, v);
    }
  } else {
    for (size_t i = 0; i < old_total; ++i) old_keys[i] = std::to_string(i);
    for (size_t i = 0; i < new_total; ++i) new_keys[i] = std::to_string(i);
  }

  size_t prefix = 0;
  while (prefix < old_total && prefix < new_total && old_keys[prefix] == new_keys[prefix]) {
    ++prefix;
  }

  size_t suffix = 0;
  while (suffix < (old_total - prefix) && suffix < (new_total - prefix) &&
         old_keys[old_total - 1 - suffix] == new_keys[new_total - 1 - suffix]) {
    ++suffix;
  }

  std::vector<int64_t> old_to_new(old_total, -1);
  std::vector<double> next_heights(new_total, est);
  std::vector<uint8_t> next_measured(new_total, 0);

  for (size_t i = 0; i < prefix; ++i) {
    old_to_new[i] = static_cast<int64_t>(i);
    next_heights[i] = st->heights.at(i);
    next_measured[i] = (i < st->measured_flags.size()) ? st->measured_flags[i] : 0;
  }

  for (size_t j = 0; j < suffix; ++j) {
    size_t oi = old_total - 1 - j;
    size_t ni = new_total - 1 - j;
    old_to_new[oi] = static_cast<int64_t>(ni);
    next_heights[ni] = st->heights.at(oi);
    next_measured[ni] = (oi < st->measured_flags.size()) ? st->measured_flags[oi] : 0;
  }

  size_t old_mid_end = old_total - suffix;
  size_t new_mid_end = new_total - suffix;
  if (prefix < old_mid_end && prefix < new_mid_end) {
    std::unordered_map<std::string, std::vector<size_t>> middle_buckets;
    middle_buckets.reserve(old_mid_end - prefix);
    for (size_t oi = prefix; oi < old_mid_end; ++oi) {
      middle_buckets[old_keys[oi]].push_back(oi);
    }
    std::unordered_map<std::string, size_t> bucket_cursor;
    bucket_cursor.reserve(middle_buckets.size());

    for (size_t ni = prefix; ni < new_mid_end; ++ni) {
      auto bit = middle_buckets.find(new_keys[ni]);
      if (bit != middle_buckets.end()) {
        size_t& cur = bucket_cursor[new_keys[ni]];
        if (cur < bit->second.size()) {
          size_t oi = bit->second[cur++];
          old_to_new[oi] = static_cast<int64_t>(ni);
          next_heights[ni] = st->heights.at(oi);
          next_measured[ni] = (oi < st->measured_flags.size()) ? st->measured_flags[oi] : 0;
        }
      } else if (old_mid_end == new_mid_end && old_to_new[ni] < 0) {
        // Same-length in-place object replacement: keep previous height until Yoga remeasures.
        next_heights[ni] = st->heights.at(ni);
        next_measured[ni] = 0;
      }
    }
  }

  st->heights.rebuild(std::move(next_heights));
  st->measured_flags = std::move(next_measured);

  // Remap currently mounted slots to their shifted indices so visible DOM nodes stay stable.
  for (auto& slot : st->pool) {
    if (slot.bound_index >= 0 && static_cast<size_t>(slot.bound_index) < old_total) {
      slot.bound_index = old_to_new[static_cast<size_t>(slot.bound_index)];
    } else {
      slot.bound_index = -1;
    }
  }

  if (should_anchor) {
    int64_t new_anchor = old_to_new[anchor_idx];
    if (new_anchor < 0) {
      for (size_t i = anchor_idx + 1; i < old_total; ++i) {
        if (old_to_new[i] >= 0) {
          new_anchor = old_to_new[i];
          break;
        }
      }
    }
    if (new_anchor < 0) {
      for (size_t i = anchor_idx; i > 0; --i) {
        if (old_to_new[i - 1] >= 0) {
          new_anchor = old_to_new[i - 1];
          break;
        }
      }
    }
    if (new_anchor >= 0) {
      double anchor_new_offset = st->heights.prefix_sum(static_cast<size_t>(new_anchor));
      double max_scroll_y = std::max(0.0, st->heights.total() - st->current_viewport_h);
      double next_y = std::clamp(anchor_new_offset + anchor_sub_offset, 0.0, max_scroll_y);
      if (std::fabs(next_y - st->current_scroll_y) > 0.01) {
        st->current_scroll_y = next_y;
        st->need_emit_scroll_offset = true;
      }
    }
  }
}

void JsRuntime::Impl::handle_variable_list_scroll(ListState* st, const ScrollMetrics& metrics) {
  if (!st || !st->is_variable_height) return;
  constexpr double kStickToBottomThreshold = 4.0;
  st->pending_target_index = -1;
  double new_y = std::max(0.0, static_cast<double>(metrics.y));
  if (metrics.viewport_height > 0.0f) {
    st->current_viewport_h = static_cast<double>(metrics.viewport_height);
  }
  if (st->stick_to_bottom) {
    double max_scroll_y = std::max(0.0, st->heights.total() - st->current_viewport_h);
    bool scrolled_up = (new_y < st->current_scroll_y - 0.5);
    bool at_bottom = (max_scroll_y - new_y) <= kStickToBottomThreshold;
    if (scrolled_up && !at_bottom) {
      st->pinned_to_bottom = false;
    } else if (at_bottom) {
      st->pinned_to_bottom = true;
    }
  }
  st->current_scroll_y = new_y;
}

JsRuntime::Impl::ListState* JsRuntime::Impl::find_list_by_scroll_id(NodeId scroll_id) noexcept {
  for (auto& [_, st] : list_states) {
    if (st && !st->disposed && st->scroll_id == scroll_id) return st.get();
  }
  return nullptr;
}

double JsRuntime::Impl::compute_list_index_target_y(const ListState& st,
                                                    size_t idx,
                                                    double view_pos,
                                                    bool nearest,
                                                    double extra_offset,
                                                    double viewport_h,
                                                    double current_y) const noexcept {
  double total_h = 0.0;
  double item_top = 0.0;
  double item_h = 0.0;
  if (st.is_variable_height) {
    total_h = st.heights.total();
    item_top = st.heights.prefix_sum(idx);
    item_h = st.heights.at(idx);
  } else {
    total_h = static_cast<double>(st.last_total == UINT32_MAX ? 0u : st.last_total) *
              static_cast<double>(st.item_height);
    item_top = static_cast<double>(idx) * static_cast<double>(st.item_height);
    item_h = static_cast<double>(st.item_height);
  }
  double max_y = std::max(0.0, total_h - viewport_h);
  double target_y = current_y;
  if (nearest) {
    double item_bottom = item_top + item_h;
    if (item_top < current_y) {
      target_y = item_top + extra_offset;
    } else if (item_bottom > current_y + viewport_h) {
      target_y = item_bottom - viewport_h + extra_offset;
    }
  } else {
    double vp = std::clamp(view_pos, 0.0, 1.0);
    target_y = item_top - (viewport_h - item_h) * vp + extra_offset;
  }
  return std::clamp(target_y, 0.0, max_y);
}

void JsRuntime::Impl::reconcile_variable_list(ListState* st,
                                              JSValueConst data_val,
                                              uint32_t total,
                                              bool same_data) {
  const double total_h = st->heights.total();
  if (std::fabs(total_h - st->last_spacer_height) > 0.01) {
    st->last_spacer_height = total_h;
    Style spacer_style;
    spacer_style.position = PositionType::Relative;
    spacer_style.height = Dimension::points(static_cast<float>(total_h));
    ops.push_back(OpSetStyle{st->spacer_id, spacer_style});
  }

  const double max_scroll_y = std::max(0.0, total_h - st->current_viewport_h);
  if (st->stick_to_bottom && st->pinned_to_bottom) {
    if (std::fabs(max_scroll_y - st->current_scroll_y) > 0.01 ||
        !st->has_emitted_initial_scroll_offset) {
      st->current_scroll_y = max_scroll_y;
      st->need_emit_scroll_offset = true;
      st->has_emitted_initial_scroll_offset = true;
    }
  } else if (st->current_scroll_y > max_scroll_y + 0.01) {
    st->current_scroll_y = max_scroll_y;
    st->need_emit_scroll_offset = true;
  } else if (st->current_scroll_y < 0.0) {
    st->current_scroll_y = 0.0;
    st->need_emit_scroll_offset = true;
  }

  uint32_t start_idx = 0;
  uint32_t end_idx = 0;
  if (total > 0) {
    size_t first_vis = st->heights.find_index_for_offset(st->current_scroll_y);
    if (first_vis >= total) first_vis = total - 1;

    double bottom_y = st->current_scroll_y + st->current_viewport_h;
    size_t end_vis = st->heights.find_index_for_offset(bottom_y);
    if (end_vis < total && st->heights.prefix_sum(end_vis) < bottom_y - 0.01) {
      ++end_vis;
    }

    size_t os = static_cast<size_t>(std::max(0, st->overscan));
    start_idx = static_cast<uint32_t>((first_vis > os) ? (first_vis - os) : 0);
    end_idx = static_cast<uint32_t>(std::min(static_cast<size_t>(total), end_vis + os));
  }
  uint32_t count = end_idx - start_idx;

  st->last_start = start_idx;
  st->last_end = end_idx;
  st->last_total = total;

  while (st->pool.size() > count) {
    auto slot = std::move(st->pool.back());
    st->pool.pop_back();
    if (slot.root_node_id != kInvalidNodeId) {
      emit_remove_child(st->spacer_id, slot.root_node_id);
    }
    dispose_each_row(slot.row);
  }

  std::vector<uint8_t> index_covered(count, 0);
  std::vector<size_t> free_slots;
  free_slots.reserve(st->pool.size());

  graph.batch([&]() {
    for (size_t s = 0; s < st->pool.size(); ++s) {
      auto& slot = st->pool[s];
      if (slot.bound_index >= static_cast<int64_t>(start_idx) &&
          slot.bound_index < static_cast<int64_t>(end_idx)) {
        uint32_t offset = static_cast<uint32_t>(slot.bound_index) - start_idx;
        index_covered[offset] = 1;
        uint32_t real_idx = static_cast<uint32_t>(slot.bound_index);
        float target_top = static_cast<float>(st->heights.prefix_sum(real_idx));
        if (slot.root_node_id != kInvalidNodeId &&
            std::fabs(slot.last_slot_top - target_top) > 0.01f) {
          slot.last_slot_top = target_top;
          ops.push_back(OpSetSlotOffset{slot.root_node_id, target_top, 0.0f});
        }
        if (!same_data && JS_IsArray(data_val)) {
          JSValue item = JS_GetPropertyUint32(ctx, data_val, real_idx);
          if (!js_strict_equal(ctx, get_signal_val(slot.row.item_sig), item)) {
            set_signal_val(slot.row.item_sig, item);
            graph.notify_signal(slot.row.item_sig);
          }
          JS_FreeValue(ctx, item);
        }
        JSValue idx_v = JS_NewUint32(ctx, real_idx);
        if (!js_strict_equal(ctx, get_signal_val(slot.row.index_sig), idx_v)) {
          set_signal_val(slot.row.index_sig, idx_v);
          graph.notify_signal(slot.row.index_sig);
        }
        JS_FreeValue(ctx, idx_v);
      } else {
        free_slots.push_back(s);
      }
    }

    size_t free_cursor = 0;
    for (uint32_t offset = 0; offset < count; ++offset) {
      if (index_covered[offset]) continue;
      uint32_t real_idx = start_idx + offset;
      float target_top = static_cast<float>(st->heights.prefix_sum(real_idx));
      JSValue item = JS_IsArray(data_val) ? JS_GetPropertyUint32(ctx, data_val, real_idx) : JS_UNDEFINED;

      if (free_cursor < free_slots.size()) {
        auto& slot = st->pool[free_slots[free_cursor++]];
        slot.bound_index = real_idx;
        if (slot.root_node_id != kInvalidNodeId) {
          slot.last_slot_top = target_top;
          ops.push_back(OpSetSlotOffset{slot.root_node_id, target_top, 0.0f});
        }
        if (!js_strict_equal(ctx, get_signal_val(slot.row.item_sig), item)) {
          set_signal_val(slot.row.item_sig, item);
          graph.notify_signal(slot.row.item_sig);
        }
        JSValue idx_v = JS_NewUint32(ctx, real_idx);
        if (!js_strict_equal(ctx, get_signal_val(slot.row.index_sig), idx_v)) {
          set_signal_val(slot.row.index_sig, idx_v);
          graph.notify_signal(slot.row.index_sig);
        }
        JS_FreeValue(ctx, idx_v);
      } else {
        ListSlot slot;
        slot.bound_index = real_idx;
        slot.last_slot_top = target_top;
        slot.row.owner = graph.create_child_owner(std::nullopt, st->parent_owner);
        slot.row.item_sig = graph.create_signal();
        slot.row.index_sig = graph.create_signal();
        JSValue item_fn = make_signal_js(slot.row.item_sig, item);
        JSValue idx_v = JS_NewUint32(ctx, real_idx);
        JSValue index_fn = make_signal_js(slot.row.index_sig, idx_v);
        JS_FreeValue(ctx, idx_v);

        slot.row.item_fn_handle = retain(item_fn);
        slot.row.index_fn_handle = retain(index_fn);

        graph.run_with_owner(slot.row.owner, [&]() {
          JSValueConst rfn = get_retained(st->render_fn_handle);
          JSValue args[2] = {item_fn, index_fn};
          JSValue rendered = JS_Call(ctx, rfn, JS_UNDEFINED, 2, args);
          if (!JS_IsException(rendered)) {
            slot.row.result_handle = retain(rendered);
            NodeId nid = unwrap_node(rendered);
            if (nid != kInvalidNodeId) {
              slot.root_node_id = nid;
              ops.push_back(OpSetSlotOffset{nid, target_top, 0.0f});
              emit_insert_child(st->spacer_id, nid, kInvalidNodeId);
            }
          } else {
            report_error(format_js_exception(ctx));
          }
          JS_FreeValue(ctx, rendered);
        });

        JS_FreeValue(ctx, item_fn);
        JS_FreeValue(ctx, index_fn);
        st->pool.push_back(std::move(slot));
      }

      JS_FreeValue(ctx, item);
    }
  });

  if (st->need_emit_scroll_offset) {
    st->need_emit_scroll_offset = false;
    bool animated = st->pending_scroll_animated;
    st->pending_scroll_animated = false;
    ops.push_back(OpSetScrollOffset{
        st->scroll_id, Point{0.0f, static_cast<float>(st->current_scroll_y)}, animated});
    JSValue sy = JS_NewFloat64(ctx, st->current_scroll_y);
    set_signal_val(st->scroll_y_sig, sy);
    JS_FreeValue(ctx, sy);
  }

  if (st->sticky_indices_accessor_handle != 0) {
    refresh_sticky_indices(st, total);
    reconcile_sticky_header(st, data_val, total, st->current_scroll_y, same_data);
  }
}

void JsRuntime::Impl::refresh_sticky_indices(ListState* st, uint32_t total) {
  st->sticky_indices.clear();
  if (st->sticky_indices_accessor_handle == 0 || total == 0) return;
  JSValueConst acc = get_retained(st->sticky_indices_accessor_handle);
  JSValue arr = JS_IsFunction(ctx, acc) ? JS_Call(ctx, acc, JS_UNDEFINED, 0, nullptr)
                                        : JS_DupValue(ctx, acc);
  if (JS_IsException(arr)) {
    report_error(format_js_exception(ctx));
    JS_FreeValue(ctx, arr);
    return;
  }
  if (JS_IsArray(arr)) {
    JSValue lv = JS_GetProperty(ctx, arr, atoms.length);
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    st->sticky_indices.reserve(len);
    for (uint32_t i = 0; i < len; ++i) {
      JSValue v = JS_GetPropertyUint32(ctx, arr, i);
      int64_t idx = -1;
      if (JS_IsNumber(v) && JS_ToInt64(ctx, &idx, v) == 0 && idx >= 0 &&
          static_cast<uint64_t>(idx) < total) {
        st->sticky_indices.push_back(static_cast<uint32_t>(idx));
      }
      JS_FreeValue(ctx, v);
    }
    std::sort(st->sticky_indices.begin(), st->sticky_indices.end());
    st->sticky_indices.erase(std::unique(st->sticky_indices.begin(), st->sticky_indices.end()),
                             st->sticky_indices.end());
  }
  JS_FreeValue(ctx, arr);
}

void JsRuntime::Impl::clear_sticky_header(ListState* st) {
  if (st->sticky_wrapper_id != kInvalidNodeId) {
    emit_remove_child(st->spacer_id, st->sticky_wrapper_id);
    dispose_each_row(st->sticky_slot.row);
    destroy_node_subtree(st->sticky_wrapper_id);
    st->sticky_wrapper_id = kInvalidNodeId;
    st->sticky_slot = ListSlot{};
  }
  st->active_sticky_index = -1;
  st->last_sticky_top = -1.0f;
}

void JsRuntime::Impl::reconcile_sticky_header(ListState* st,
                                              JSValueConst data_val,
                                              uint32_t total,
                                              double scroll_y,
                                              bool same_data) {
  if (st->sticky_indices.empty() || total == 0 || !JS_IsArray(data_val)) {
    clear_sticky_header(st);
    return;
  }

  auto item_top = [&](uint32_t idx) -> double {
    if (st->is_variable_height) return st->heights.prefix_sum(idx);
    return static_cast<double>(idx) * static_cast<double>(st->item_height);
  };
  auto item_height = [&](uint32_t idx) -> double {
    if (st->is_variable_height) return st->heights.at(idx);
    return static_cast<double>(st->item_height);
  };

  auto upper = std::upper_bound(
      st->sticky_indices.begin(),
      st->sticky_indices.end(),
      scroll_y + 0.5,
      [&](double sy, uint32_t idx) { return sy < item_top(idx); });
  if (upper == st->sticky_indices.begin()) {
    clear_sticky_header(st);
    return;
  }

  auto active_it = upper - 1;
  uint32_t active_idx = *active_it;
  double active_top = item_top(active_idx);
  if (scroll_y <= active_top + 0.5) {
    clear_sticky_header(st);
    return;
  }

  double header_h = (st->sticky_measured_height > 0.5f)
                        ? static_cast<double>(st->sticky_measured_height)
                        : item_height(active_idx);
  double pinned_top = scroll_y;
  if (upper != st->sticky_indices.end()) {
    double next_top = item_top(*upper);
    double max_pinned = next_top - header_h;
    if (pinned_top > max_pinned) {
      pinned_top = max_pinned;
    }
  }
  pinned_top = std::max(active_top, pinned_top);
  float target_top = static_cast<float>(pinned_top);

  JSValue item = JS_GetPropertyUint32(ctx, data_val, active_idx);
  if (st->sticky_wrapper_id == kInvalidNodeId) {
    NodeId wrap_id = alloc_node_id();
    set_node_tag(wrap_id, Tag::View);
    ops.push_back(OpCreateElement{wrap_id, Tag::View});
    Style ws;
    ws.z_index = 100;
    ws.explicit_mask |= kExplicitZIndex;
    ops.push_back(OpSetStyle{wrap_id, ws});
    ops.push_back(OpSetSlotOffset{wrap_id, target_top, 0.0f});
    emit_insert_child(st->spacer_id, wrap_id, kInvalidNodeId);

    st->sticky_wrapper_id = wrap_id;
    st->last_sticky_top = target_top;
    st->active_sticky_index = static_cast<int64_t>(active_idx);

    ListSlot& slot = st->sticky_slot;
    slot = ListSlot{};
    slot.bound_index = static_cast<int64_t>(active_idx);
    slot.row.owner = graph.create_child_owner(std::nullopt, st->parent_owner);
    slot.row.item_sig = graph.create_signal();
    slot.row.index_sig = graph.create_signal();
    JSValue item_fn = make_signal_js(slot.row.item_sig, item);
    JSValue idx_v = JS_NewUint32(ctx, active_idx);
    JSValue index_fn = make_signal_js(slot.row.index_sig, idx_v);
    JS_FreeValue(ctx, idx_v);
    slot.row.item_fn_handle = retain(item_fn);
    slot.row.index_fn_handle = retain(index_fn);

    graph.run_with_owner(slot.row.owner, [&]() {
      JSValueConst rfn = get_retained(st->render_fn_handle);
      JSValue args[2] = {item_fn, index_fn};
      JSValue rendered = JS_Call(ctx, rfn, JS_UNDEFINED, 2, args);
      if (!JS_IsException(rendered)) {
        slot.row.result_handle = retain(rendered);
        NodeId nid = unwrap_node(rendered);
        if (nid != kInvalidNodeId) {
          slot.root_node_id = nid;
          emit_insert_child(wrap_id, nid, kInvalidNodeId);
        }
      } else {
        report_error(format_js_exception(ctx));
      }
      JS_FreeValue(ctx, rendered);
    });
    JS_FreeValue(ctx, item_fn);
    JS_FreeValue(ctx, index_fn);
  } else {
    if (std::fabs(st->last_sticky_top - target_top) > 0.01f) {
      st->last_sticky_top = target_top;
      ops.push_back(OpSetSlotOffset{st->sticky_wrapper_id, target_top, 0.0f});
    }
    bool idx_changed = (st->active_sticky_index != static_cast<int64_t>(active_idx));
    if (idx_changed || !same_data) {
      st->active_sticky_index = static_cast<int64_t>(active_idx);
      st->sticky_slot.bound_index = static_cast<int64_t>(active_idx);
      graph.batch([&]() {
        if (!js_strict_equal(ctx, get_signal_val(st->sticky_slot.row.item_sig), item)) {
          set_signal_val(st->sticky_slot.row.item_sig, item);
          graph.notify_signal(st->sticky_slot.row.item_sig);
        }
        JSValue idx_v = JS_NewUint32(ctx, active_idx);
        if (!js_strict_equal(ctx, get_signal_val(st->sticky_slot.row.index_sig), idx_v)) {
          set_signal_val(st->sticky_slot.row.index_sig, idx_v);
          graph.notify_signal(st->sticky_slot.row.index_sig);
        }
        JS_FreeValue(ctx, idx_v);
      });
    }
  }
  JS_FreeValue(ctx, item);
}

bool JsRuntime::Impl::sync_variable_list_layouts(
    const std::function<std::optional<Bounds>(NodeId)>& get_frame) {
  bool any_changed = false;

  for (auto& [_, st_ptr] : list_states) {
    ListState* st = st_ptr.get();
    if (!st || st->disposed || !st->is_variable_height) continue;

    bool viewport_changed = false;
    if (auto scroll_frame = get_frame(st->scroll_id);
        scroll_frame.has_value() && scroll_frame->height > 0.0f) {
      double vh = static_cast<double>(scroll_frame->height);
      if (std::fabs(vh - st->current_viewport_h) > 0.5) {
        st->current_viewport_h = vh;
        viewport_changed = true;
        JSValue vh_v = JS_NewFloat64(ctx, vh);
        set_signal_val(st->viewport_h_sig, vh_v);
        JS_FreeValue(ctx, vh_v);
      }
    }

    const size_t total = st->heights.size();
    const size_t anchor_idx =
        (total > 0) ? std::min(st->heights.find_index_for_offset(st->current_scroll_y), total - 1)
                    : 0;
    const bool has_pending_target =
        (st->pending_target_index >= 0 && static_cast<size_t>(st->pending_target_index) < total);
    const bool should_anchor =
        (!has_pending_target) && (!st->pinned_to_bottom) && (st->current_scroll_y > 0.5) && (total > 0);
    bool height_changed = false;
    double anchor_dy = 0.0;

    for (const auto& slot : st->pool) {
      if (slot.bound_index < 0 || static_cast<size_t>(slot.bound_index) >= total) continue;
      if (slot.root_node_id == kInvalidNodeId) continue;
      auto frame = get_frame(slot.root_node_id);
      if (!frame.has_value()) continue;

      size_t idx = static_cast<size_t>(slot.bound_index);
      double measured_h = std::max(0.0, static_cast<double>(frame->height));
      if (idx < st->measured_flags.size()) {
        st->measured_flags[idx] = 1;
      }
      double prev_h = st->heights.at(idx);
      if (std::fabs(measured_h - prev_h) > 0.01) {
        double dh = st->heights.update(idx, measured_h);
        height_changed = true;
        if (should_anchor && idx < anchor_idx) {
          anchor_dy += dh;
        }
      }
    }

    if (st->sticky_wrapper_id != kInvalidNodeId) {
      if (auto sf = get_frame(st->sticky_wrapper_id); sf.has_value() && sf->height > 0.5f) {
        if (std::fabs(st->sticky_measured_height - sf->height) > 0.5f) {
          st->sticky_measured_height = sf->height;
          if (st->last_data_handle != 0) {
            reconcile_sticky_header(
                st, get_retained(st->last_data_handle), static_cast<uint32_t>(total),
                st->current_scroll_y, /*same_data=*/true);
            any_changed = true;
          }
        }
      }
    }

    if (!height_changed && !viewport_changed) {
      st->pending_target_index = -1;
      continue;
    }

    if (has_pending_target) {
      double next_y = compute_list_index_target_y(*st,
                                                  static_cast<size_t>(st->pending_target_index),
                                                  st->pending_target_view_pos,
                                                  st->pending_target_nearest,
                                                  st->pending_target_offset,
                                                  st->current_viewport_h,
                                                  st->current_scroll_y);
      if (std::fabs(next_y - st->current_scroll_y) > 0.5) {
        st->current_scroll_y = next_y;
        st->need_emit_scroll_offset = true;
      }
      st->pending_target_index = -1;
    } else if (std::fabs(anchor_dy) > 0.01) {
      double max_scroll_y = std::max(0.0, st->heights.total() - st->current_viewport_h);
      double next_y = std::clamp(st->current_scroll_y + anchor_dy, 0.0, max_scroll_y);
      if (std::fabs(next_y - st->current_scroll_y) > 0.01) {
        st->current_scroll_y = next_y;
        st->need_emit_scroll_offset = true;
      }
    }

    size_t ops_before = ops.size();
    JSValueConst data_val = get_retained(st->last_data_handle);
    reconcile_variable_list(st, data_val, static_cast<uint32_t>(total), /*same_data=*/true);
    if (ops.size() > ops_before) {
      any_changed = true;
    }
  }

  return any_changed;
}

// ---- Native Virtualized List Component (Ring-Buffer + Absolute Positioning!) ----
JSValue JsRuntime::Impl::js_list_component(JSContext* ctx,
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

    for (const char* prop_name :
         {"onKeyDown", "onKeyUp", "onFocus", "onBlur", "ref", "showsIndicator", "smoothWheel"}) {
      JSValue pv = JS_GetPropertyStr(ctx, props, prop_name);
      if (!JS_IsUndefined(pv) && !JS_IsNull(pv)) {
        self->apply_prop(scroll_id, prop_name, pv);
      }
      JS_FreeValue(ctx, pv);
    }
  }

  NodeId spacer_id = self->alloc_node_id();
  self->set_node_tag(spacer_id, Tag::View);
  self->ops.push_back(OpCreateElement{spacer_id, Tag::View});
  self->emit_insert_child(scroll_id, spacer_id, kInvalidNodeId);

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

    JSValue kfn = JS_GetProperty(ctx, props, self->atoms.key);
    if (JS_IsFunction(ctx, kfn)) {
      st->key_fn_handle = self->retain(kfn);
    }
    JS_FreeValue(ctx, kfn);
  }

  {
    bool has_fixed_item_height = false;
    JSValue ih = JS_GetProperty(ctx, props, self->atoms.itemHeight);
    if (JS_IsNumber(ih)) {
      double v = 48.0;
      JS_ToFloat64(ctx, &v, ih);
      if (v > 1.0) {
        st->item_height = static_cast<float>(v);
        has_fixed_item_height = true;
      }
    }
    JS_FreeValue(ctx, ih);

    if (!has_fixed_item_height) {
      JSValue eih = JS_GetProperty(ctx, props, self->atoms.estimatedItemHeight);
      if (JS_IsNumber(eih)) {
        double v = 48.0;
        JS_ToFloat64(ctx, &v, eih);
        if (v > 1.0) {
          st->is_variable_height = true;
          st->estimated_item_height = static_cast<float>(v);
        }
      }
      JS_FreeValue(ctx, eih);
    }

    JSValue os = JS_GetProperty(ctx, props, self->atoms.overscan);
    if (JS_IsNumber(os)) {
      int32_t v = 4;
      JS_ToInt32(ctx, &v, os);
      st->overscan = std::max(0, v);
    }
    JS_FreeValue(ctx, os);

    JSPropertyDescriptor sb_desc{};
    if (JS_GetOwnProperty(ctx, &sb_desc, props, self->atoms.stickToBottom) > 0) {
      if ((sb_desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, sb_desc.getter)) {
        st->stick_to_bottom_accessor_handle = self->retain(sb_desc.getter);
      } else {
        st->stick_to_bottom = (JS_ToBool(ctx, sb_desc.value) > 0);
        st->pinned_to_bottom = st->stick_to_bottom;
      }
      JS_FreeValue(ctx, sb_desc.value);
      JS_FreeValue(ctx, sb_desc.getter);
      JS_FreeValue(ctx, sb_desc.setter);
    }

    JSPropertyDescriptor st_desc{};
    if (JS_GetOwnProperty(ctx, &st_desc, props, self->atoms.stickyHeaderIndices) > 0) {
      if ((st_desc.flags & JS_PROP_GETSET) && JS_IsFunction(ctx, st_desc.getter)) {
        st->sticky_indices_accessor_handle = self->retain(st_desc.getter);
      } else if (!JS_IsUndefined(st_desc.value) && !JS_IsNull(st_desc.value)) {
        st->sticky_indices_accessor_handle = self->retain(st_desc.value);
      }
      JS_FreeValue(ctx, st_desc.value);
      JS_FreeValue(ctx, st_desc.getter);
      JS_FreeValue(ctx, st_desc.setter);
    }
  }

  double init_vh =
      (self->current_env.window_size.height > 0.0f) ? self->current_env.window_size.height : 640.0;
  {
    JSValue evh = JS_GetProperty(ctx, props, self->atoms.estimatedViewportHeight);
    if (JS_IsNumber(evh)) {
      double v = 640.0;
      JS_ToFloat64(ctx, &v, evh);
      if (v > 0.0) init_vh = v;
    }
    JS_FreeValue(ctx, evh);
  }

  st->current_viewport_h = init_vh;
  st->scroll_y_sig = self->graph.create_signal();
  st->viewport_h_sig = self->graph.create_signal();
  JSValue zero_v = JS_NewFloat64(ctx, 0.0);
  JSValue vh_v = JS_NewFloat64(ctx, init_vh);
  self->set_signal_val(st->scroll_y_sig, zero_v);
  self->set_signal_val(st->viewport_h_sig, vh_v);
  JS_FreeValue(ctx, zero_v);
  JS_FreeValue(ctx, vh_v);

  if (st->is_variable_height) {
    ++self->dynamic_list_count;
  }

  self->list_states[sid] = std::move(state);

  self->graph.on_cleanup([self, sid]() {
    auto it = self->list_states.find(sid);
    if (it == self->list_states.end()) return;
    auto st_ptr = std::move(it->second);
    self->list_states.erase(it);
    st_ptr->disposed = true;
    if (st_ptr->is_variable_height && self->dynamic_list_count > 0) {
      --self->dynamic_list_count;
    }
    for (auto& slot : st_ptr->pool) {
      self->dispose_each_row(slot.row);
    }
    st_ptr->pool.clear();
    if (st_ptr->sticky_wrapper_id != kInvalidNodeId) {
      self->dispose_each_row(st_ptr->sticky_slot.row);
      self->destroy_node_subtree(st_ptr->sticky_wrapper_id);
      st_ptr->sticky_wrapper_id = kInvalidNodeId;
    }
    self->free_signal(st_ptr->scroll_y_sig);
    self->free_signal(st_ptr->viewport_h_sig);
    self->release(st_ptr->data_accessor_handle);
    self->release(st_ptr->render_fn_handle);
    self->release(st_ptr->key_fn_handle);
    self->release(st_ptr->stick_to_bottom_accessor_handle);
    self->release(st_ptr->sticky_indices_accessor_handle);
    self->release(st_ptr->last_data_handle);
  });

  if (st->is_variable_height) {
    // ---- Variable-height virtualized path (Fenwick tree + measured height feedback) ----
    self->graph.create_effect([self, sid]() {
      auto it = self->list_states.find(sid);
      if (it == self->list_states.end()) return;
      ListState* st = it->second.get();
      if (st->disposed || st->render_fn_handle == 0) return;

      self->graph.track_signal(st->scroll_y_sig);
      self->graph.track_signal(st->viewport_h_sig);

      if (st->stick_to_bottom_accessor_handle != 0) {
        JSValue sb = JS_Call(self->ctx,
                             self->get_retained(st->stick_to_bottom_accessor_handle),
                             JS_UNDEFINED,
                             0,
                             nullptr);
        if (!JS_IsException(sb)) {
          bool next_sb = (JS_ToBool(self->ctx, sb) > 0);
          if (next_sb && !st->stick_to_bottom) {
            st->pinned_to_bottom = true;
          } else if (!next_sb) {
            st->pinned_to_bottom = false;
          }
          st->stick_to_bottom = next_sb;
        } else {
          self->report_error(format_js_exception(self->ctx));
        }
        JS_FreeValue(self->ctx, sb);
      }

      double scroll_y = 0.0;
      double viewport_h = st->current_viewport_h;
      JS_ToFloat64(self->ctx, &scroll_y, self->get_signal_val(st->scroll_y_sig));
      JS_ToFloat64(self->ctx, &viewport_h, self->get_signal_val(st->viewport_h_sig));
      st->current_scroll_y = std::max(0.0, scroll_y);
      if (viewport_h > 0.0) st->current_viewport_h = viewport_h;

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

      bool same_data =
          (st->last_data_handle != 0) &&
          js_strict_equal(self->ctx, self->get_retained(st->last_data_handle), data_val);

      if (!same_data || st->last_total == UINT32_MAX) {
        self->reconcile_variable_data(st, data_val, total);
        self->set_retained(st->last_data_handle, data_val);
      }

      self->reconcile_variable_list(st, data_val, total, same_data);
      JS_FreeValue(self->ctx, data_val);
    });
  } else {
    // ---- Fixed-itemHeight O(1) fast path (UNTOUCHED for zero-regression benchmark speed!) ----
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

      bool same_data =
          (st->last_data_handle != 0) &&
          js_strict_equal(self->ctx, self->get_retained(st->last_data_handle), data_val);

      if (same_data && start_idx == st->last_start && end_idx == st->last_end &&
          total == st->last_total) {
        if (st->sticky_indices_accessor_handle != 0) {
          self->refresh_sticky_indices(st, total);
          self->reconcile_sticky_header(st, data_val, total, scroll_y, /*same_data=*/true);
        }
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
          self->emit_remove_child(st->spacer_id, slot.root_node_id);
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
              self->ops.push_back(OpSetSlotOffset{slot.root_node_id,
                                                  static_cast<float>(real_idx) * st->item_height,
                                                  st->item_height});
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
                  self->emit_insert_child(st->spacer_id, nid, kInvalidNodeId);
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

      if (st->sticky_indices_accessor_handle != 0) {
        self->refresh_sticky_indices(st, total);
        self->reconcile_sticky_header(st, data_val, total, scroll_y, same_data);
      }
      JS_FreeValue(self->ctx, data_val);
    });
  }

  return self->wrap_node(scroll_id);
}

}  // namespace cppsh
