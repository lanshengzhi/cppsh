#include "runtime_impl.hpp"

namespace cppsh {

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

    for (const char* prop_name : {"onKeyDown", "onKeyUp", "onFocus", "onBlur", "ref"}) {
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

    JS_FreeValue(self->ctx, data_val);
  });

  return self->wrap_node(scroll_id);
}

}  // namespace cppsh
