#pragma once

#include "cppsh/core/style.hpp"

namespace cppsh {

// Pure C++ declarative visual transition runner (lives on the platform main thread beside
// views that use `transition*`, stepped by GdkFrameClock with zero Yoga/JS round-trips).
// Mid-flight updates begin from the current interpolated state (CSS / UIKit beginFromCurrentState).
class StyleTransitionState {
 public:
  // Seeds initial state without animation (used on first mount before transitions can run).
  void reset(const ViewStyle& style) noexcept;

  // Sets a new target ViewStyle at `now_ms`.
  // Returns true if an animated transition is now running.
  bool set_target(const ViewStyle& target, double now_ms);

  // Advances an active transition to `now_ms`.
  // Returns true if `current()` changed (caller should redraw).
  bool step(double now_ms);

  [[nodiscard]] bool initialized() const noexcept { return initialized_; }
  [[nodiscard]] bool is_running() const noexcept { return running_; }
  [[nodiscard]] const ViewStyle& current() const noexcept { return current_; }
  [[nodiscard]] const ViewStyle& target() const noexcept { return target_; }

 private:
  void evaluate_at(double now_ms);

  bool initialized_ = false;
  bool running_ = false;
  ViewStyle from_;
  ViewStyle target_;
  ViewStyle current_;
  StyleTransition spec_;
  double start_ms_ = 0.0;
};

}  // namespace cppsh
