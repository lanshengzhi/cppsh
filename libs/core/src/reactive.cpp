#include "cppsh/core/reactive.hpp"

#include <algorithm>
#include <utility>

namespace cppsh {

ReactiveGraph::~ReactiveGraph() {
  for (size_t i = owners_.size(); i > 0; --i) {
    auto& slot = owners_[i - 1];
    if (slot.alive && !slot.parent.has_value()) {
      dispose_owner(OwnerId{static_cast<uint32_t>(i - 1), slot.generation});
    }
  }
}

ReactiveGraph::OwnerSlot* ReactiveGraph::get_owner(OwnerId id) noexcept {
  if (!id.valid() || id.index >= owners_.size()) return nullptr;
  auto& slot = owners_[id.index];
  if (!slot.alive || slot.generation != id.generation) return nullptr;
  return &slot;
}

const ReactiveGraph::OwnerSlot* ReactiveGraph::get_owner(OwnerId id) const noexcept {
  if (!id.valid() || id.index >= owners_.size()) return nullptr;
  const auto& slot = owners_[id.index];
  if (!slot.alive || slot.generation != id.generation) return nullptr;
  return &slot;
}

ReactiveGraph::SignalSlot* ReactiveGraph::get_signal(SignalId id) noexcept {
  if (!id.valid() || id.index >= signals_.size()) return nullptr;
  auto& slot = signals_[id.index];
  if (!slot.alive || slot.generation != id.generation) return nullptr;
  return &slot;
}

const ReactiveGraph::SignalSlot* ReactiveGraph::get_signal(SignalId id) const noexcept {
  if (!id.valid() || id.index >= signals_.size()) return nullptr;
  const auto& slot = signals_[id.index];
  if (!slot.alive || slot.generation != id.generation) return nullptr;
  return &slot;
}

ReactiveGraph::CompSlot* ReactiveGraph::get_comp(ComputationId id) noexcept {
  if (!id.valid() || id.index >= comps_.size()) return nullptr;
  auto& slot = comps_[id.index];
  if (!slot.alive || slot.generation != id.generation) return nullptr;
  return &slot;
}

const ReactiveGraph::CompSlot* ReactiveGraph::get_comp(ComputationId id) const noexcept {
  if (!id.valid() || id.index >= comps_.size()) return nullptr;
  const auto& slot = comps_[id.index];
  if (!slot.alive || slot.generation != id.generation) return nullptr;
  return &slot;
}

bool ReactiveGraph::is_owner_alive(OwnerId owner) const noexcept {
  return get_owner(owner) != nullptr;
}

bool ReactiveGraph::is_signal_alive(SignalId id) const noexcept {
  return get_signal(id) != nullptr;
}

std::optional<OwnerId> ReactiveGraph::current_owner() const noexcept {
  if (current_owner_.has_value()) return current_owner_;
  if (lazy_owner_comp_.has_value()) {
    if (const auto* c = get_comp(*lazy_owner_comp_)) {
      if (c->own_scope.valid()) return c->own_scope;
      return c->parent_owner;
    }
  }
  return std::nullopt;
}

std::optional<OwnerId> ReactiveGraph::ensure_current_owner() {
  if (current_owner_.has_value()) return current_owner_;
  if (lazy_owner_comp_.has_value()) {
    ComputationId cid = *lazy_owner_comp_;
    auto* c = get_comp(cid);
    if (!c) return std::nullopt;
    if (!c->own_scope.valid()) {
      std::optional<OwnerId> ctx_parent = c->parent_owner;
      OwnerId scope = create_child_owner(std::nullopt, ctx_parent);
      c = get_comp(cid);
      if (!c) {
        dispose_owner(scope);
        return std::nullopt;
      }
      c->own_scope = scope;
    }
    current_owner_ = c->own_scope;
    return current_owner_;
  }
  return std::nullopt;
}

OwnerId ReactiveGraph::create_child_owner(std::optional<OwnerId> parent,
                                          std::optional<OwnerId> context_parent) {
  uint32_t idx = 0;
  if (!free_owners_.empty()) {
    idx = free_owners_.back();
    free_owners_.pop_back();
  } else {
    idx = static_cast<uint32_t>(owners_.size());
    owners_.emplace_back();
  }
  auto& slot = owners_[idx];
  slot.generation += 1;
  if (slot.generation == 0) slot.generation = 1;
  slot.alive = true;
  slot.parent = parent;
  slot.context_parent = context_parent.has_value() ? context_parent : parent;
  slot.children.clear();
  slot.computations.clear();
  slot.cleanups.clear();
  slot.contexts.clear();
  slot.error_handler = nullptr;

  OwnerId id{idx, slot.generation};
  if (parent.has_value()) {
    if (auto* p = get_owner(*parent)) {
      p->children.push_back(id);
    }
  }
  return id;
}

OwnerId ReactiveGraph::create_root(const std::function<void(OwnerId)>& fn) {
  OwnerId root = create_child_owner(std::nullopt, current_owner());
  auto prev_owner = current_owner_;
  auto prev_observer = current_observer_;
  auto prev_lazy = lazy_owner_comp_;
  current_owner_ = root;
  current_observer_ = std::nullopt;
  lazy_owner_comp_ = std::nullopt;
  try {
    fn(root);
  } catch (...) {
    current_owner_ = prev_owner;
    current_observer_ = prev_observer;
    lazy_owner_comp_ = prev_lazy;
    throw;
  }
  current_owner_ = prev_owner;
  current_observer_ = prev_observer;
  lazy_owner_comp_ = prev_lazy;
  return root;
}

void ReactiveGraph::run_with_owner(OwnerId owner, const std::function<void()>& fn) {
  auto prev_owner = current_owner_;
  auto prev_observer = current_observer_;
  auto prev_lazy = lazy_owner_comp_;
  current_owner_ = owner;
  current_observer_ = std::nullopt;
  lazy_owner_comp_ = std::nullopt;
  try {
    fn();
  } catch (...) {
    current_owner_ = prev_owner;
    current_observer_ = prev_observer;
    lazy_owner_comp_ = prev_lazy;
    throw;
  }
  current_owner_ = prev_owner;
  current_observer_ = prev_observer;
  lazy_owner_comp_ = prev_lazy;
}

void ReactiveGraph::on_cleanup(std::function<void()> fn) {
  auto owner_id = ensure_current_owner();
  if (!owner_id.has_value()) return;
  if (auto* owner = get_owner(*owner_id)) {
    owner->cleanups.push_back(std::move(fn));
  }
}

void ReactiveGraph::set_context(uint32_t context_id, uint32_t value_handle) {
  auto owner_id = ensure_current_owner();
  if (!owner_id.has_value()) return;
  if (auto* owner = get_owner(*owner_id)) {
    for (auto& entry : owner->contexts) {
      if (entry.context_id == context_id) {
        entry.value_handle = value_handle;
        return;
      }
    }
    owner->contexts.push_back(ContextEntry{context_id, value_handle});
  }
}

std::optional<uint32_t> ReactiveGraph::get_context(uint32_t context_id) const noexcept {
  auto cur = current_owner();
  while (cur.has_value()) {
    const auto* owner = get_owner(*cur);
    if (!owner) break;
    for (const auto& entry : owner->contexts) {
      if (entry.context_id == context_id) {
        return entry.value_handle;
      }
    }
    cur = owner->context_parent;
  }
  return std::nullopt;
}

void ReactiveGraph::set_error_handler(std::function<void(const std::string&)> handler) {
  auto owner_id = ensure_current_owner();
  if (!owner_id.has_value()) return;
  if (auto* owner = get_owner(*owner_id)) {
    owner->error_handler = std::move(handler);
  }
}

bool ReactiveGraph::dispatch_error(const std::string& error) {
  auto cur = current_owner();
  while (cur.has_value()) {
    auto* owner = get_owner(*cur);
    if (!owner) break;
    if (owner->error_handler) {
      auto handler = owner->error_handler;
      untracked([&]() { handler(error); });
      return true;
    }
    cur = owner->context_parent;
  }
  return false;
}

void ReactiveGraph::dispose_owner(OwnerId owner_id) {
  auto* slot = get_owner(owner_id);
  if (!slot) return;

  auto parent = slot->parent;
  auto children = std::move(slot->children);
  auto computations = std::move(slot->computations);
  auto cleanups = std::move(slot->cleanups);

  slot->alive = false;
  slot->parent = std::nullopt;
  slot->context_parent = std::nullopt;
  slot->children.clear();
  slot->computations.clear();
  slot->cleanups.clear();
  slot->contexts.clear();
  slot->error_handler = nullptr;
  free_owners_.push_back(owner_id.index);

  if (parent.has_value()) {
    if (auto* p = get_owner(*parent)) {
      std::erase(p->children, owner_id);
    }
  }

  for (auto it = children.rbegin(); it != children.rend(); ++it) {
    dispose_owner(*it);
  }

  for (auto it = computations.rbegin(); it != computations.rend(); ++it) {
    dispose_computation(*it);
  }

  auto prev_observer = current_observer_;
  current_observer_ = std::nullopt;
  for (auto it = cleanups.rbegin(); it != cleanups.rend(); ++it) {
    if (*it) (*it)();
  }
  current_observer_ = prev_observer;
}

SignalId ReactiveGraph::create_signal() {
  uint32_t idx = 0;
  if (!free_signals_.empty()) {
    idx = free_signals_.back();
    free_signals_.pop_back();
  } else {
    idx = static_cast<uint32_t>(signals_.size());
    signals_.emplace_back();
  }
  auto& slot = signals_[idx];
  slot.generation += 1;
  if (slot.generation == 0) slot.generation = 1;
  slot.alive = true;
  slot.subscribers.clear();
  return SignalId{idx, slot.generation};
}

void ReactiveGraph::dispose_signal(SignalId id) {
  auto* slot = get_signal(id);
  if (!slot) return;
  slot->alive = false;
  slot->subscribers.clear();
  free_signals_.push_back(id.index);
}

void ReactiveGraph::track_source(const SourceRef& ref) {
  if (!current_observer_.has_value()) return;
  ComputationId obs_id = *current_observer_;
  auto* obs = get_comp(obs_id);
  if (!obs) return;

  // Fast path: unchanged dependency order -> O(1), zero allocations, zero unlinks!
  if (obs->dep_cursor < obs->sources.size() && obs->sources[obs->dep_cursor] == ref) {
    ++obs->dep_cursor;
    return;
  }

  // Already tracked earlier in this run? Skip duplicate edge.
  for (uint32_t i = 0; i < obs->dep_cursor; ++i) {
    if (obs->sources[i] == ref) return;
  }

  // Check if ref already exists later in obs->sources; if so, swap into dep_cursor!
  for (size_t i = obs->dep_cursor + 1; i < obs->sources.size(); ++i) {
    if (obs->sources[i] == ref) {
      std::swap(obs->sources[obs->dep_cursor], obs->sources[i]);
      ++obs->dep_cursor;
      return;
    }
  }

  // New dependency: link it and place at dep_cursor.
  if (ref.is_memo) {
    auto* memo = get_comp(ComputationId{ref.index, ref.generation});
    if (!memo) return;
    memo->subscribers.push_back(obs_id);
  } else {
    auto* sig = get_signal(SignalId{ref.index, ref.generation});
    if (!sig) return;
    sig->subscribers.push_back(obs_id);
  }

  obs = get_comp(obs_id);
  if (!obs) return;
  obs->sources.push_back(ref);
  if (obs->dep_cursor + 1 < obs->sources.size()) {
    std::swap(obs->sources[obs->dep_cursor], obs->sources.back());
  }
  ++obs->dep_cursor;
}

void ReactiveGraph::track_signal(SignalId id) {
  if (!current_observer_.has_value()) return;
  if (!get_signal(id)) return;
  track_source(SourceRef{false, id.index, id.generation});
}

void ReactiveGraph::notify_signal(SignalId id) {
  auto* sig = get_signal(id);
  if (!sig) return;

  // mark_downstream never mutates signal subscribers, so zero vector copy is needed!
  const auto& subs = sig->subscribers;
  for (size_t i = 0; i < subs.size(); ++i) {
    mark_downstream(subs[i], CompState::Stale);
  }

  if (batch_depth_ == 0) {
    flush();
  }
}

ComputationId ReactiveGraph::create_memo(std::function<bool()> evaluate) {
  auto owner_id = ensure_current_owner();

  uint32_t idx = 0;
  if (!free_comps_.empty()) {
    idx = free_comps_.back();
    free_comps_.pop_back();
  } else {
    idx = static_cast<uint32_t>(comps_.size());
    comps_.emplace_back();
  }

  auto& slot = comps_[idx];
  slot.generation += 1;
  if (slot.generation == 0) slot.generation = 1;
  slot.alive = true;
  slot.kind = CompKind::Memo;
  slot.state = CompState::Stale;
  slot.parent_owner = owner_id;
  slot.own_scope = OwnerId{};
  slot.sources.clear();
  slot.dep_cursor = 0;
  slot.subscribers.clear();
  slot.memo_eval = std::move(evaluate);
  slot.effect_exec = nullptr;

  ComputationId id{idx, slot.generation};
  if (owner_id.has_value()) {
    if (auto* owner = get_owner(*owner_id)) {
      owner->computations.push_back(id);
    }
  }

  run_computation(id);
  return id;
}

void ReactiveGraph::track_memo(ComputationId id) {
  if (!get_comp(id)) return;
  update_if_necessary(id);

  if (!current_observer_.has_value()) return;
  if (*current_observer_ == id) return;
  if (!get_comp(id)) return;
  track_source(SourceRef{true, id.index, id.generation});
}

ComputationId ReactiveGraph::create_effect(std::function<void()> execute) {
  auto owner_id = ensure_current_owner();

  uint32_t idx = 0;
  if (!free_comps_.empty()) {
    idx = free_comps_.back();
    free_comps_.pop_back();
  } else {
    idx = static_cast<uint32_t>(comps_.size());
    comps_.emplace_back();
  }

  auto& slot = comps_[idx];
  slot.generation += 1;
  if (slot.generation == 0) slot.generation = 1;
  slot.alive = true;
  slot.kind = CompKind::Effect;
  slot.state = CompState::Stale;
  slot.parent_owner = owner_id;
  slot.own_scope = OwnerId{};
  slot.sources.clear();
  slot.dep_cursor = 0;
  slot.subscribers.clear();
  slot.memo_eval = nullptr;
  slot.effect_exec = std::move(execute);

  ComputationId id{idx, slot.generation};
  if (owner_id.has_value()) {
    if (auto* owner = get_owner(*owner_id)) {
      owner->computations.push_back(id);
    }
  }

  run_computation(id);
  return id;
}

void ReactiveGraph::unlink_source_at(ComputationId id, const SourceRef& src) {
  auto swap_pop_erase = [](std::vector<ComputationId>& vec, ComputationId target) {
    for (size_t i = 0; i < vec.size(); ++i) {
      if (vec[i] == target) {
        vec[i] = vec.back();
        vec.pop_back();
        return;
      }
    }
  };
  if (src.is_memo) {
    if (auto* memo = get_comp(ComputationId{src.index, src.generation})) {
      swap_pop_erase(memo->subscribers, id);
    }
  } else {
    if (auto* sig = get_signal(SignalId{src.index, src.generation})) {
      swap_pop_erase(sig->subscribers, id);
    }
  }
}

void ReactiveGraph::unlink_sources_from(ComputationId id, size_t start_index) {
  auto* comp = get_comp(id);
  if (!comp || start_index >= comp->sources.size()) return;
  for (size_t i = start_index; i < comp->sources.size(); ++i) {
    unlink_source_at(id, comp->sources[i]);
  }
  comp->sources.resize(start_index);
}

void ReactiveGraph::dispose_computation(ComputationId id) {
  auto* comp = get_comp(id);
  if (!comp) return;

  unlink_sources_from(id, 0);
  auto own_scope = comp->own_scope;
  comp->alive = false;
  comp->own_scope = OwnerId{};
  comp->subscribers.clear();
  comp->memo_eval = nullptr;
  comp->effect_exec = nullptr;
  free_comps_.push_back(id.index);

  if (own_scope.valid()) {
    dispose_owner(own_scope);
  }
}

void ReactiveGraph::mark_downstream(ComputationId id, CompState target_state) {
  auto* comp = get_comp(id);
  if (!comp) return;

  if (static_cast<uint8_t>(comp->state) >= static_cast<uint8_t>(target_state)) {
    return;
  }
  comp->state = target_state;

  if (comp->kind == CompKind::Effect) {
    pending_effects_.push_back(id);
    return;
  }

  // mark_downstream never modifies subscribers vectors -> zero copy!
  const auto& subs = comp->subscribers;
  for (size_t i = 0; i < subs.size(); ++i) {
    mark_downstream(subs[i], CompState::Check);
  }
}

void ReactiveGraph::update_if_necessary(ComputationId id) {
  auto* comp = get_comp(id);
  if (!comp) return;

  if (comp->state == CompState::Check) {
    // Check upstream memos without copying comp->sources in the common case.
    for (size_t i = 0;; ++i) {
      comp = get_comp(id);
      if (!comp || comp->state == CompState::Stale || i >= comp->sources.size()) break;
      SourceRef src = comp->sources[i];
      if (src.is_memo) {
        update_if_necessary(ComputationId{src.index, src.generation});
      }
    }
    comp = get_comp(id);
    if (!comp) return;
    if (comp->state == CompState::Check) {
      comp->state = CompState::Clean;
    }
  }

  if (comp->state == CompState::Stale) {
    run_computation(id);
  }
}

void ReactiveGraph::run_computation(ComputationId id) {
  auto* comp = get_comp(id);
  if (!comp) return;

  // Dispose previous inner owner only if one was lazily created.
  if (comp->own_scope.valid()) {
    OwnerId old_scope = comp->own_scope;
    comp->own_scope = OwnerId{};
    dispose_owner(old_scope);
    comp = get_comp(id);
    if (!comp) return;
  }

  comp->dep_cursor = 0;
  comp->state = CompState::Clean;

  auto prev_owner = current_owner_;
  auto prev_observer = current_observer_;
  auto prev_lazy = lazy_owner_comp_;
  current_owner_ = std::nullopt;
  current_observer_ = id;
  lazy_owner_comp_ = id;

  auto restore = [&]() {
    current_owner_ = prev_owner;
    current_observer_ = prev_observer;
    lazy_owner_comp_ = prev_lazy;
  };

  if (comp->kind == CompKind::Memo) {
    bool changed = false;
    try {
      // Safe to invoke through reference/copy; copy only if re-entrancy could resize comps_.
      if (comp->memo_eval) {
        auto eval = comp->memo_eval;
        changed = eval();
      }
    } catch (...) {
      restore();
      unlink_sources_from(id, get_comp(id) ? get_comp(id)->dep_cursor : 0);
      throw;
    }
    restore();

    if (auto* refreshed = get_comp(id)) {
      if (refreshed->dep_cursor < refreshed->sources.size()) {
        unlink_sources_from(id, refreshed->dep_cursor);
      }
      if (changed) {
        for (size_t i = 0; i < refreshed->subscribers.size(); ++i) {
          ComputationId sub = refreshed->subscribers[i];
          if (current_observer_.has_value() && *current_observer_ == sub) {
            continue;
          }
          if (auto* sub_comp = get_comp(sub)) {
            if (sub_comp->state != CompState::Stale) {
              sub_comp->state = CompState::Stale;
              if (sub_comp->kind == CompKind::Effect) {
                pending_effects_.push_back(sub);
              }
            }
          }
        }
      }
    }
  } else {
    try {
      if (comp->effect_exec) {
        auto exec = comp->effect_exec;
        exec();
      }
    } catch (...) {
      restore();
      unlink_sources_from(id, get_comp(id) ? get_comp(id)->dep_cursor : 0);
      throw;
    }
    restore();
    if (auto* refreshed = get_comp(id)) {
      if (refreshed->dep_cursor < refreshed->sources.size()) {
        unlink_sources_from(id, refreshed->dep_cursor);
      }
    }
  }
}

void ReactiveGraph::batch(const std::function<void()>& fn) {
  ++batch_depth_;
  try {
    fn();
  } catch (...) {
    --batch_depth_;
    throw;
  }
  --batch_depth_;
  if (batch_depth_ == 0) {
    flush();
  }
}

void ReactiveGraph::untracked(const std::function<void()>& fn) {
  auto prev = current_observer_;
  current_observer_ = std::nullopt;
  try {
    fn();
  } catch (...) {
    current_observer_ = prev;
    throw;
  }
  current_observer_ = prev;
}

void ReactiveGraph::flush() {
  if (flushing_) return;
  flushing_ = true;
  try {
    while (!pending_effects_.empty()) {
      flush_queue_.swap(pending_effects_);
      pending_effects_.clear();
      for (size_t i = 0; i < flush_queue_.size(); ++i) {
        update_if_necessary(flush_queue_[i]);
      }
      flush_queue_.clear();
    }
  } catch (...) {
    flushing_ = false;
    throw;
  }
  flushing_ = false;
}

}  // namespace cppsh
