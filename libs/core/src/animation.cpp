#include "cppsh/core/animation.hpp"

#include <algorithm>
#include <cmath>

namespace cppsh {

namespace {

inline double eval_easing(EasingKind kind, double t) noexcept {
  t = std::clamp(t, 0.0, 1.0);
  switch (kind) {
    case EasingKind::Linear:
      return t;
    case EasingKind::EaseIn:
      return t * t * t;
    case EasingKind::EaseOut: {
      double inv = 1.0 - t;
      return 1.0 - inv * inv * inv;
    }
    case EasingKind::EaseInOut:
      if (t < 0.5) {
        return 4.0 * t * t * t;
      } else {
        double inv = -2.0 * t + 2.0;
        return 1.0 - (inv * inv * inv) * 0.5;
      }
  }
  return t;
}

}  // namespace

double InterpolateRange::evaluate(double input) const noexcept {
  double span = in_max - in_min;
  double ratio = (std::fabs(span) > 1e-9) ? ((input - in_min) / span) : 0.0;
  if (clamp) {
    ratio = std::clamp(ratio, 0.0, 1.0);
  }
  return out_min + ratio * (out_max - out_min);
}

void Animator::clear() {
  values_.clear();
  active_ids_.clear();
  node_bindings_.clear();
  dirty_nodes_.clear();
  dirty_stamp_.clear();
  current_stamp_ = 1;
}

Animator::ValueSlot& Animator::ensure_slot(AnimId id) {
  if (id >= values_.size()) {
    values_.resize(static_cast<size_t>(id) + 1);
  }
  auto& s = values_[id];
  s.alive = true;
  return s;
}

void Animator::activate(AnimId id) {
  auto& s = values_[id];
  if (s.active) return;
  s.active = true;
  s.active_pos = static_cast<uint32_t>(active_ids_.size());
  active_ids_.push_back(id);
}

void Animator::deactivate(AnimId id) {
  if (id >= values_.size()) return;
  auto& s = values_[id];
  if (!s.active) return;
  uint32_t pos = s.active_pos;
  AnimId back_id = active_ids_.back();
  active_ids_[pos] = back_id;
  values_[back_id].active_pos = pos;
  active_ids_.pop_back();
  s.active = false;
  s.driver_kind = DriverKind::Idle;
}

void Animator::mark_node_dirty(NodeId node_id) {
  if (node_id == kInvalidNodeId) return;
  if (node_id >= dirty_stamp_.size()) {
    dirty_stamp_.resize(static_cast<size_t>(node_id) + 1, 0);
  }
  if (dirty_stamp_[node_id] != current_stamp_) {
    dirty_stamp_[node_id] = current_stamp_;
    dirty_nodes_.push_back(node_id);
  }
}

void Animator::mark_dependents_dirty(const ValueSlot& slot) {
  for (NodeId nid : slot.dependent_nodes) {
    mark_node_dirty(nid);
  }
}

void Animator::apply(const AnimOp& op) {
  if (const auto* create = std::get_if<AnimOpCreate>(&op)) {
    if (create->id == kInvalidAnimId) return;
    auto& vn = ensure_slot(create->id);
    deactivate(create->id);
    vn.value = create->initial;
    vn.driver_kind = DriverKind::Idle;
    mark_dependents_dirty(vn);
  } else if (const auto* setv = std::get_if<AnimOpSetValue>(&op)) {
    if (setv->id == kInvalidAnimId) return;
    auto& vn = ensure_slot(setv->id);
    deactivate(setv->id);
    vn.value = setv->value;
    vn.driver_kind = DriverKind::Idle;
    mark_dependents_dirty(vn);
  } else if (const auto* timing = std::get_if<AnimOpStartTiming>(&op)) {
    if (timing->id == kInvalidAnimId) return;
    auto& vn = ensure_slot(timing->id);
    if (timing->duration_ms <= 0.0) {
      deactivate(timing->id);
      vn.value = timing->to_value;
      vn.driver_kind = DriverKind::Idle;
      mark_dependents_dirty(vn);
    } else {
      vn.driver_kind = DriverKind::Timing;
      vn.timing = TimingState{
          vn.value,
          timing->to_value,
          timing->duration_ms / 1000.0,
          0.0,
          timing->easing,
      };
      activate(timing->id);
    }
  } else if (const auto* spring = std::get_if<AnimOpStartSpring>(&op)) {
    if (spring->id == kInvalidAnimId) return;
    auto& vn = ensure_slot(spring->id);
    double cur_vel = (vn.driver_kind == DriverKind::Spring) ? vn.spring.velocity : 0.0;
    vn.driver_kind = DriverKind::Spring;
    vn.spring = SpringState{
        spring->to_value,
        cur_vel,
        std::max(1.0, spring->stiffness),
        std::max(0.1, spring->damping),
        std::max(0.01, spring->mass),
    };
    activate(spring->id);
  } else if (const auto* stop = std::get_if<AnimOpStop>(&op)) {
    deactivate(stop->id);
  } else if (const auto* bind = std::get_if<AnimOpBind>(&op)) {
    if (bind->id == kInvalidAnimId || bind->node_id == kInvalidNodeId) return;
    auto& vec = node_bindings_[bind->node_id];
    // Replace existing binding on same (node_id, prop)
    for (auto it = vec.begin(); it != vec.end(); ++it) {
      if (it->prop == bind->prop) {
        AnimId old_aid = it->anim_id;
        vec.erase(it);
        // Remove node_id from old_aid's dependents if no other binding references it
        bool still_ref = false;
        for (const auto& b : vec) {
          if (b.anim_id == old_aid) {
            still_ref = true;
            break;
          }
        }
        if (!still_ref && old_aid < values_.size()) {
          std::erase(values_[old_aid].dependent_nodes, bind->node_id);
        }
        break;
      }
    }
    vec.push_back(Binding{
        bind->id,
        bind->node_id,
        bind->prop,
        bind->range.has_value(),
        bind->range.value_or(InterpolateRange{}),
    });

    auto& vn = ensure_slot(bind->id);
    if (std::find(vn.dependent_nodes.begin(), vn.dependent_nodes.end(), bind->node_id) ==
        vn.dependent_nodes.end()) {
      vn.dependent_nodes.push_back(bind->node_id);
    }
    mark_node_dirty(bind->node_id);
  } else if (const auto* unbind = std::get_if<AnimOpUnbindNode>(&op)) {
    auto it = node_bindings_.find(unbind->node_id);
    if (it != node_bindings_.end()) {
      for (const auto& b : it->second) {
        if (b.anim_id < values_.size()) {
          std::erase(values_[b.anim_id].dependent_nodes, unbind->node_id);
        }
      }
      node_bindings_.erase(it);
      mark_node_dirty(unbind->node_id);
    }
  } else if (const auto* dst = std::get_if<AnimOpDestroy>(&op)) {
    if (dst->id < values_.size() && values_[dst->id].alive) {
      deactivate(dst->id);
      auto deps = std::move(values_[dst->id].dependent_nodes);
      values_[dst->id].dependent_nodes.clear();
      values_[dst->id].alive = false;
      for (NodeId nid : deps) {
        if (auto it = node_bindings_.find(nid); it != node_bindings_.end()) {
          std::erase_if(it->second, [&](const Binding& b) { return b.anim_id == dst->id; });
          if (it->second.empty()) node_bindings_.erase(it);
        }
      }
    }
  }
}

std::optional<double> Animator::value_of(AnimId id) const noexcept {
  if (id >= values_.size() || !values_[id].alive) return std::nullopt;
  return values_[id].value;
}

AnimTransform Animator::compute_node_transform(NodeId node_id) const {
  AnimTransform tr;
  auto it = node_bindings_.find(node_id);
  if (it == node_bindings_.end()) return tr;

  for (const auto& b : it->second) {
    if (b.anim_id >= values_.size() || !values_[b.anim_id].alive) continue;
    double v = values_[b.anim_id].value;
    if (b.has_range) {
      v = b.range.evaluate(v);
    }
    float fv = static_cast<float>(v);
    switch (b.prop) {
      case AnimProp::Opacity:
        tr.opacity = std::clamp(fv, 0.0f, 1.0f);
        break;
      case AnimProp::TranslateX:
        tr.translate_x = fv;
        break;
      case AnimProp::TranslateY:
        tr.translate_y = fv;
        break;
      case AnimProp::Scale:
        tr.scale = fv;
        break;
      case AnimProp::Rotation:
        tr.rotation_deg = fv;
        break;
    }
  }
  return tr;
}

std::vector<NodeAnimUpdate> Animator::flush_dirty() {
  if (dirty_nodes_.empty()) return {};

  std::vector<NodeAnimUpdate> out;
  out.reserve(dirty_nodes_.size());
  for (NodeId nid : dirty_nodes_) {
    out.push_back(NodeAnimUpdate{nid, compute_node_transform(nid)});
  }
  dirty_nodes_.clear();
  ++current_stamp_;
  if (current_stamp_ == 0) {
    std::fill(dirty_stamp_.begin(), dirty_stamp_.end(), 0);
    current_stamp_ = 1;
  }
  return out;
}

std::vector<NodeAnimUpdate> Animator::step(double dt_seconds) {
  if (active_ids_.empty()) {
    return flush_dirty();
  }
  dt_seconds = std::clamp(dt_seconds, 0.0, 0.1);

  // Iterate backward so swap-and-pop deactivation is O(1) and safe!
  for (size_t i = active_ids_.size(); i > 0; --i) {
    AnimId id = active_ids_[i - 1];
    auto& vn = values_[id];
    bool settled = false;

    if (vn.driver_kind == DriverKind::Timing) {
      auto& timing = vn.timing;
      timing.elapsed_s += dt_seconds;
      double t = (timing.duration_s > 0.0) ? (timing.elapsed_s / timing.duration_s) : 1.0;
      if (t >= 1.0) {
        vn.value = timing.to;
        settled = true;
      } else {
        double eased = eval_easing(timing.easing, t);
        vn.value = timing.from + (timing.to - timing.from) * eased;
      }
      mark_dependents_dirty(vn);
    } else if (vn.driver_kind == DriverKind::Spring) {
      auto& spring = vn.spring;
      constexpr double kMaxSubStep = 0.004;
      double remaining = dt_seconds;
      double x = vn.value;
      double v = spring.velocity;
      double inv_mass = 1.0 / spring.mass;
      while (remaining > 0.0) {
        double h = std::min(remaining, kMaxSubStep);
        double force = -spring.stiffness * (x - spring.target) - spring.damping * v;
        v += (force * inv_mass) * h;
        x += v * h;
        remaining -= h;
      }
      vn.value = x;
      spring.velocity = v;
      if (std::fabs(x - spring.target) < 0.0005 && std::fabs(v) < 0.0005) {
        vn.value = spring.target;
        settled = true;
      }
      mark_dependents_dirty(vn);
    } else {
      settled = true;
    }

    if (settled) {
      deactivate(id);
    }
  }

  return flush_dirty();
}

}  // namespace cppsh
