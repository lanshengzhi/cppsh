#include "cppsh/core/animation.hpp"

#include <algorithm>
#include <cmath>

namespace cppsh {

namespace {

double eval_easing(EasingKind kind, double t) noexcept {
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
  bindings_.clear();
  dirty_nodes_.clear();
}

void Animator::apply(const AnimOp& op) {
  auto mark_dependents = [this](AnimId id) {
    for (const auto& b : bindings_) {
      if (b.anim_id == id) {
        dirty_nodes_.push_back(b.node_id);
      }
    }
  };

  if (const auto* create = std::get_if<AnimOpCreate>(&op)) {
    values_[create->id] = ValueNode{create->initial, std::monostate{}};
    mark_dependents(create->id);
  } else if (const auto* setv = std::get_if<AnimOpSetValue>(&op)) {
    auto& vn = values_[setv->id];
    vn.value = setv->value;
    vn.driver = std::monostate{};
    mark_dependents(setv->id);
  } else if (const auto* timing = std::get_if<AnimOpStartTiming>(&op)) {
    auto& vn = values_[timing->id];
    if (timing->duration_ms <= 0.0) {
      vn.value = timing->to_value;
      vn.driver = std::monostate{};
      mark_dependents(timing->id);
    } else {
      vn.driver = TimingState{
          vn.value,
          timing->to_value,
          timing->duration_ms / 1000.0,
          0.0,
          timing->easing,
      };
    }
  } else if (const auto* spring = std::get_if<AnimOpStartSpring>(&op)) {
    auto& vn = values_[spring->id];
    double cur_vel = 0.0;
    if (const auto* prev = std::get_if<SpringState>(&vn.driver)) {
      cur_vel = prev->velocity;
    }
    vn.driver = SpringState{
        spring->to_value,
        cur_vel,
        std::max(1.0, spring->stiffness),
        std::max(0.1, spring->damping),
        std::max(0.01, spring->mass),
    };
  } else if (const auto* stop = std::get_if<AnimOpStop>(&op)) {
    if (auto it = values_.find(stop->id); it != values_.end()) {
      it->second.driver = std::monostate{};
    }
  } else if (const auto* bind = std::get_if<AnimOpBind>(&op)) {
    // Replace existing binding on same (node_id, prop)
    std::erase_if(bindings_, [&](const Binding& b) {
      return b.node_id == bind->node_id && b.prop == bind->prop;
    });
    bindings_.push_back(Binding{bind->id, bind->node_id, bind->prop, bind->range});
    dirty_nodes_.push_back(bind->node_id);
  } else if (const auto* unbind = std::get_if<AnimOpUnbindNode>(&op)) {
    std::erase_if(bindings_, [&](const Binding& b) { return b.node_id == unbind->node_id; });
    dirty_nodes_.push_back(unbind->node_id);
  } else if (const auto* dst = std::get_if<AnimOpDestroy>(&op)) {
    values_.erase(dst->id);
    std::erase_if(bindings_, [&](const Binding& b) { return b.anim_id == dst->id; });
  }
}

bool Animator::has_active_animations() const noexcept {
  for (const auto& [id, vn] : values_) {
    if (!std::holds_alternative<std::monostate>(vn.driver)) {
      return true;
    }
  }
  return false;
}

std::optional<double> Animator::value_of(AnimId id) const noexcept {
  auto it = values_.find(id);
  if (it == values_.end()) return std::nullopt;
  return it->second.value;
}

AnimTransform Animator::compute_node_transform(NodeId node_id) const {
  AnimTransform tr;
  for (const auto& b : bindings_) {
    if (b.node_id != node_id) continue;
    auto it = values_.find(b.anim_id);
    if (it == values_.end()) continue;
    double v = it->second.value;
    if (b.range.has_value()) {
      v = b.range->evaluate(v);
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
  std::sort(dirty_nodes_.begin(), dirty_nodes_.end());
  dirty_nodes_.erase(std::unique(dirty_nodes_.begin(), dirty_nodes_.end()), dirty_nodes_.end());

  std::vector<NodeAnimUpdate> out;
  out.reserve(dirty_nodes_.size());
  for (NodeId nid : dirty_nodes_) {
    out.push_back(NodeAnimUpdate{nid, compute_node_transform(nid)});
  }
  dirty_nodes_.clear();
  return out;
}

std::vector<NodeAnimUpdate> Animator::step(double dt_seconds) {
  dt_seconds = std::clamp(dt_seconds, 0.0, 0.1);  // Cap dt to 100ms for stability on frame hiccups

  for (auto& [id, vn] : values_) {
    if (auto* timing = std::get_if<TimingState>(&vn.driver)) {
      timing->elapsed_s += dt_seconds;
      double t = (timing->duration_s > 0.0) ? (timing->elapsed_s / timing->duration_s) : 1.0;
      if (t >= 1.0) {
        vn.value = timing->to;
        vn.driver = std::monostate{};
      } else {
        double eased = eval_easing(timing->easing, t);
        vn.value = timing->from + (timing->to - timing->from) * eased;
      }
      for (const auto& b : bindings_) {
        if (b.anim_id == id) dirty_nodes_.push_back(b.node_id);
      }
    } else if (auto* spring = std::get_if<SpringState>(&vn.driver)) {
      // Sub-stepped semi-implicit Euler (4ms max sub-step) for unconditionally stable springs
      constexpr double kMaxSubStep = 0.004;
      double remaining = dt_seconds;
      double x = vn.value;
      double v = spring->velocity;
      while (remaining > 0.0) {
        double h = std::min(remaining, kMaxSubStep);
        double force = -spring->stiffness * (x - spring->target) - spring->damping * v;
        double accel = force / spring->mass;
        v += accel * h;
        x += v * h;
        remaining -= h;
      }
      vn.value = x;
      spring->velocity = v;
      if (std::fabs(x - spring->target) < 0.0005 && std::fabs(v) < 0.0005) {
        vn.value = spring->target;
        vn.driver = std::monostate{};
      }
      for (const auto& b : bindings_) {
        if (b.anim_id == id) dirty_nodes_.push_back(b.node_id);
      }
    }
  }

  return flush_dirty();
}

}  // namespace cppsh
