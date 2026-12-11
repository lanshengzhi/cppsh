#include "cppsh/core/reactive.hpp"

#include <algorithm>
#include <utility>

namespace cppsh {

ReactiveGraph::~ReactiveGraph() {
  // Dispose all live root owners in reverse order so cleanups run deterministically.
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

OwnerId ReactiveGraph::create_child_owner(std::optional<OwnerId> parent) {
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
  slot.children.clear();
  slot.computations.clear();
  slot.cleanups.clear();

  OwnerId id{idx, slot.generation};
  if (parent.has_value()) {
    if (auto* p = get_owner(*parent)) {
      p->children.push_back(id);
    }
  }
  return id;
}

OwnerId ReactiveGraph::create_root(const std::function<void(OwnerId)>& fn) {
  OwnerId root = create_child_owner(std::nullopt);
  auto prev_owner = current_owner_;
  auto prev_observer = current_observer_;
  current_owner_ = root;
  current_observer_ = std::nullopt;
  try {
    fn(root);
  } catch (...) {
    current_owner_ = prev_owner;
    current_observer_ = prev_observer;
    throw;
  }
  current_owner_ = prev_owner;
  current_observer_ = prev_observer;
  return root;
}

void ReactiveGraph::run_with_owner(OwnerId owner, const std::function<void()>& fn) {
  auto prev_owner = current_owner_;
  auto prev_observer = current_observer_;
  current_owner_ = owner;
  current_observer_ = std::nullopt;
  try {
    fn();
  } catch (...) {
    current_owner_ = prev_owner;
    current_observer_ = prev_observer;
    throw;
  }
  current_owner_ = prev_owner;
  current_observer_ = prev_observer;
}

void ReactiveGraph::on_cleanup(std::function<void()> fn) {
  if (!current_owner_.has_value()) return;
  if (auto* owner = get_owner(*current_owner_)) {
    owner->cleanups.push_back(std::move(fn));
  }
}

void ReactiveGraph::dispose_owner(OwnerId owner_id) {
  auto* slot = get_owner(owner_id);
  if (!slot) return;

  // Move children, computations, and cleanups out before mutating vectors.
  auto parent = slot->parent;
  auto children = std::move(slot->children);
  auto computations = std::move(slot->computations);
  auto cleanups = std::move(slot->cleanups);

  slot->alive = false;
  slot->parent = std::nullopt;
  slot->children.clear();
  slot->computations.clear();
  slot->cleanups.clear();
  free_owners_.push_back(owner_id.index);

  if (parent.has_value()) {
    if (auto* p = get_owner(*parent)) {
      std::erase(p->children, owner_id);
    }
  }

  // Dispose children in reverse creation order
  for (auto it = children.rbegin(); it != children.rend(); ++it) {
    dispose_owner(*it);
  }

  // Dispose owned computations
  for (auto it = computations.rbegin(); it != computations.rend(); ++it) {
    dispose_computation(*it);
  }

  // Run cleanups untracked in reverse order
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

void ReactiveGraph::track_signal(SignalId id) {
  if (!current_observer_.has_value()) return;
  auto* sig = get_signal(id);
  auto* obs = get_comp(*current_observer_);
  if (!sig || !obs) return;

  SourceRef ref{false, id.index, id.generation};
  if (std::find(obs->sources.begin(), obs->sources.end(), ref) == obs->sources.end()) {
    obs->sources.push_back(ref);
    sig->subscribers.push_back(*current_observer_);
  }
}

void ReactiveGraph::notify_signal(SignalId id) {
  auto* sig = get_signal(id);
  if (!sig) return;

  auto subs = sig->subscribers;  // Copy because downstream may mutate
  for (ComputationId sub_id : subs) {
    mark_downstream(sub_id, CompState::Stale);
  }

  if (batch_depth_ == 0) {
    flush();
  }
}

ComputationId ReactiveGraph::create_memo(std::function<bool()> evaluate) {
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
  slot.parent_owner = current_owner_;
  slot.own_scope = OwnerId{};
  slot.sources.clear();
  slot.subscribers.clear();
  slot.memo_eval = std::move(evaluate);
  slot.effect_exec = nullptr;

  ComputationId id{idx, slot.generation};
  if (current_owner_.has_value()) {
    if (auto* owner = get_owner(*current_owner_)) {
      owner->computations.push_back(id);
    }
  }

  // Eagerly compute initial value
  run_computation(id);
  return id;
}

void ReactiveGraph::track_memo(ComputationId id) {
  if (!get_comp(id)) return;
  update_if_necessary(id);

  if (!current_observer_.has_value()) return;
  if (*current_observer_ == id) return;
  auto* memo = get_comp(id);
  auto* obs = get_comp(*current_observer_);
  if (!memo || !obs) return;

  SourceRef ref{true, id.index, id.generation};
  if (std::find(obs->sources.begin(), obs->sources.end(), ref) == obs->sources.end()) {
    obs->sources.push_back(ref);
    memo->subscribers.push_back(*current_observer_);
  }
}

ComputationId ReactiveGraph::create_effect(std::function<void()> execute) {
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
  slot.parent_owner = current_owner_;
  slot.own_scope = OwnerId{};
  slot.sources.clear();
  slot.subscribers.clear();
  slot.memo_eval = nullptr;
  slot.effect_exec = std::move(execute);

  ComputationId id{idx, slot.generation};
  if (current_owner_.has_value()) {
    if (auto* owner = get_owner(*current_owner_)) {
      owner->computations.push_back(id);
    }
  }

  run_computation(id);
  return id;
}

void ReactiveGraph::unlink_sources(ComputationId id) {
  auto* comp = get_comp(id);
  if (!comp) return;
  for (const auto& src : comp->sources) {
    if (src.is_memo) {
      if (auto* memo = get_comp(ComputationId{src.index, src.generation})) {
        std::erase(memo->subscribers, id);
      }
    } else {
      if (auto* sig = get_signal(SignalId{src.index, src.generation})) {
        std::erase(sig->subscribers, id);
      }
    }
  }
  comp->sources.clear();
}

void ReactiveGraph::dispose_computation(ComputationId id) {
  auto* comp = get_comp(id);
  if (!comp) return;

  unlink_sources(id);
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
    // Already at least as dirty as target_state
    return;
  }
  comp->state = target_state;

  if (comp->kind == CompKind::Effect) {
    pending_effects_.push_back(id);
    return;
  }

  // Memo: propagate Check downstream
  auto subs = comp->subscribers;
  for (ComputationId sub : subs) {
    mark_downstream(sub, CompState::Check);
  }
}

void ReactiveGraph::update_if_necessary(ComputationId id) {
  auto* comp = get_comp(id);
  if (!comp) return;

  if (comp->state == CompState::Check) {
    auto sources = comp->sources;
    for (const auto& src : sources) {
      if (src.is_memo) {
        update_if_necessary(ComputationId{src.index, src.generation});
        comp = get_comp(id);
        if (!comp) return;
        if (comp->state == CompState::Stale) {
          break;
        }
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

  // Dispose previous inner owner before re-running
  if (comp->own_scope.valid()) {
    OwnerId old_scope = comp->own_scope;
    comp->own_scope = OwnerId{};
    dispose_owner(old_scope);
  }

  comp = get_comp(id);
  if (!comp) return;

  unlink_sources(id);
  OwnerId scope = create_child_owner(std::nullopt);
  comp = get_comp(id);
  if (!comp) {
    dispose_owner(scope);
    return;
  }
  comp->own_scope = scope;
  comp->state = CompState::Clean;

  auto prev_owner = current_owner_;
  auto prev_observer = current_observer_;
  current_owner_ = scope;
  current_observer_ = id;

  if (comp->kind == CompKind::Memo) {
    auto eval = comp->memo_eval;
    bool changed = false;
    try {
      changed = eval ? eval() : false;
    } catch (...) {
      current_owner_ = prev_owner;
      current_observer_ = prev_observer;
      throw;
    }
    current_owner_ = prev_owner;
    current_observer_ = prev_observer;

    if (changed) {
      if (auto* refreshed = get_comp(id)) {
        auto subs = refreshed->subscribers;
        for (ComputationId sub : subs) {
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
    auto exec = comp->effect_exec;
    try {
      if (exec) exec();
    } catch (...) {
      current_owner_ = prev_owner;
      current_observer_ = prev_observer;
      throw;
    }
    current_owner_ = prev_owner;
    current_observer_ = prev_observer;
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
      auto queue = std::move(pending_effects_);
      pending_effects_.clear();
      for (ComputationId eff_id : queue) {
        update_if_necessary(eff_id);
      }
    }
  } catch (...) {
    flushing_ = false;
    throw;
  }
  flushing_ = false;
}

}  // namespace cppsh
