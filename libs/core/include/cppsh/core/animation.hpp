#pragma once

#include "cppsh/core/types.hpp"

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <variant>
#include <vector>

namespace cppsh {

using AnimId = uint32_t;
inline constexpr AnimId kInvalidAnimId = 0;

enum class AnimProp : uint8_t {
  Opacity = 0,
  TranslateX = 1,
  TranslateY = 2,
  Scale = 3,
  Rotation = 4,  // degrees
};

enum class EasingKind : uint8_t {
  Linear = 0,
  EaseIn = 1,
  EaseOut = 2,
  EaseInOut = 3,
};

struct InterpolateRange {
  double in_min = 0.0;
  double in_max = 1.0;
  double out_min = 0.0;
  double out_max = 1.0;
  bool clamp = true;

  constexpr bool operator==(const InterpolateRange&) const = default;

  [[nodiscard]] double evaluate(double input) const noexcept;
};

struct AnimOpCreate {
  AnimId id = kInvalidAnimId;
  double initial = 0.0;
};

struct AnimOpSetValue {
  AnimId id = kInvalidAnimId;
  double value = 0.0;
};

struct AnimOpStartTiming {
  AnimId id = kInvalidAnimId;
  double to_value = 0.0;
  double duration_ms = 300.0;
  EasingKind easing = EasingKind::EaseInOut;
};

struct AnimOpStartSpring {
  AnimId id = kInvalidAnimId;
  double to_value = 0.0;
  double stiffness = 180.0;
  double damping = 20.0;
  double mass = 1.0;
};

struct AnimOpStop {
  AnimId id = kInvalidAnimId;
};

struct AnimOpBind {
  AnimId id = kInvalidAnimId;
  NodeId node_id = kInvalidNodeId;
  AnimProp prop = AnimProp::Opacity;
  std::optional<InterpolateRange> range;
};

struct AnimOpUnbindNode {
  NodeId node_id = kInvalidNodeId;
};

struct AnimOpDestroy {
  AnimId id = kInvalidAnimId;
};

using AnimOp = std::variant<AnimOpCreate,
                            AnimOpSetValue,
                            AnimOpStartTiming,
                            AnimOpStartSpring,
                            AnimOpStop,
                            AnimOpBind,
                            AnimOpUnbindNode,
                            AnimOpDestroy>;

// Evaluated per-node visual transform applied by the platform renderer (zero JS per frame).
struct AnimTransform {
  std::optional<float> opacity;
  float translate_x = 0.0f;
  float translate_y = 0.0f;
  float scale = 1.0f;
  float rotation_deg = 0.0f;

  constexpr bool operator==(const AnimTransform&) const = default;
  [[nodiscard]] constexpr bool is_identity() const noexcept {
    return !opacity.has_value() && translate_x == 0.0f && translate_y == 0.0f && scale == 1.0f &&
           rotation_deg == 0.0f;
  }
};

struct NodeAnimUpdate {
  NodeId node_id = kInvalidNodeId;
  AnimTransform transform;
};

// O(active) dense native animation graph evaluated on the platform main thread (GdkFrameClock).
class Animator {
 public:
  void apply(const AnimOp& op);
  void clear();

  // Steps all active timing & spring drivers by dt_seconds and returns updated node transforms.
  std::vector<NodeAnimUpdate> step(double dt_seconds);

  // Evaluates immediately without advancing time (used right after applying bind/set ops).
  std::vector<NodeAnimUpdate> flush_dirty();

  [[nodiscard]] bool has_active_animations() const noexcept { return !active_ids_.empty(); }
  [[nodiscard]] std::optional<double> value_of(AnimId id) const noexcept;

 private:
  enum class DriverKind : uint8_t { Idle = 0, Timing = 1, Spring = 2 };

  struct TimingState {
    double from = 0.0;
    double to = 0.0;
    double duration_s = 0.3;
    double elapsed_s = 0.0;
    EasingKind easing = EasingKind::EaseInOut;
  };

  struct SpringState {
    double target = 0.0;
    double velocity = 0.0;
    double stiffness = 180.0;
    double damping = 20.0;
    double mass = 1.0;
  };

  struct Binding {
    AnimId anim_id = kInvalidAnimId;
    NodeId node_id = kInvalidNodeId;
    AnimProp prop = AnimProp::Opacity;
    bool has_range = false;
    InterpolateRange range{};
  };

  struct ValueSlot {
    bool alive = false;
    bool active = false;
    uint32_t active_pos = 0;  // index in active_ids_
    double value = 0.0;
    DriverKind driver_kind = DriverKind::Idle;
    TimingState timing{};
    SpringState spring{};
    std::vector<NodeId> dependent_nodes;
  };

  ValueSlot& ensure_slot(AnimId id);
  void activate(AnimId id);
  void deactivate(AnimId id);
  void mark_node_dirty(NodeId node_id);
  void mark_dependents_dirty(const ValueSlot& slot);
  AnimTransform compute_node_transform(NodeId node_id) const;

  std::vector<ValueSlot> values_;
  std::vector<AnimId> active_ids_;
  std::unordered_map<NodeId, std::vector<Binding>> node_bindings_;

  std::vector<NodeId> dirty_nodes_;
  std::vector<uint32_t> dirty_stamp_;
  uint32_t current_stamp_ = 1;
};

}  // namespace cppsh
