#include "cppsh/core/transition.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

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

inline float lerpf(float a, float b, float t) noexcept {
  return a + (b - a) * t;
}

inline Color lerp_color(const Color& a, const Color& b, float t) noexcept {
  // Premultiplied-alpha interpolation prevents dark-fringe artifacts when transitioning
  // to/from transparent (matching CSS Color 4).
  float aa = a.a;
  float ba = b.a;
  float out_a = lerpf(aa, ba, t);
  if (out_a <= 1e-5f) {
    return Color::transparent();
  }
  float pr = lerpf(a.r * aa, b.r * ba, t);
  float pg = lerpf(a.g * aa, b.g * ba, t);
  float pb = lerpf(a.b * aa, b.b * ba, t);
  return Color{
      std::clamp(pr / out_a, 0.0f, 1.0f),
      std::clamp(pg / out_a, 0.0f, 1.0f),
      std::clamp(pb / out_a, 0.0f, 1.0f),
      std::clamp(out_a, 0.0f, 1.0f),
  };
}

inline BorderColors lerp_border_colors(const BorderColors& a,
                                       const BorderColors& b,
                                       float t) noexcept {
  return BorderColors{
      lerp_color(a.top, b.top, t),
      lerp_color(a.right, b.right, t),
      lerp_color(a.bottom, b.bottom, t),
      lerp_color(a.left, b.left, t),
  };
}

inline BorderRadii lerp_border_radii(const BorderRadii& a,
                                     const BorderRadii& b,
                                     float t) noexcept {
  return BorderRadii{
      std::max(0.0f, lerpf(a.top_left, b.top_left, t)),
      std::max(0.0f, lerpf(a.top_right, b.top_right, t)),
      std::max(0.0f, lerpf(a.bottom_right, b.bottom_right, t)),
      std::max(0.0f, lerpf(a.bottom_left, b.bottom_left, t)),
  };
}

inline std::optional<BoxShadow> lerp_box_shadow(const std::optional<BoxShadow>& a,
                                                const std::optional<BoxShadow>& b,
                                                float t) noexcept {
  if (!a.has_value() && !b.has_value()) return std::nullopt;
  BoxShadow sa = a.value_or(BoxShadow{
      b->offset_x, b->offset_y, b->blur_radius, b->spread_radius, Color::transparent(), b->inset});
  BoxShadow sb = b.value_or(BoxShadow{
      a->offset_x, a->offset_y, a->blur_radius, a->spread_radius, Color::transparent(), a->inset});
  if (sa.inset != sb.inset) {
    return (t < 0.5f) ? a : b;
  }
  BoxShadow out;
  out.offset_x = lerpf(sa.offset_x, sb.offset_x, t);
  out.offset_y = lerpf(sa.offset_y, sb.offset_y, t);
  out.blur_radius = std::max(0.0f, lerpf(sa.blur_radius, sb.blur_radius, t));
  out.spread_radius = lerpf(sa.spread_radius, sb.spread_radius, t);
  out.color = lerp_color(sa.color, sb.color, t);
  out.inset = sb.inset;
  if (out.color.is_transparent() && !b.has_value()) return std::nullopt;
  return out;
}

bool transitioned_props_differ(const ViewStyle& a, const ViewStyle& b, uint32_t props) noexcept {
  if ((props & kTransBackgroundColor) && a.background_color != b.background_color) return true;
  if ((props & kTransBorderColor) && a.border_colors != b.border_colors) return true;
  if ((props & kTransBorderRadius) && a.border_radii != b.border_radii) return true;
  if ((props & kTransOpacity) && std::fabs(a.opacity - b.opacity) > 1e-4f) return true;
  if ((props & kTransOutlineColor) && a.outline().color != b.outline().color) return true;
  if ((props & kTransOutlineWidth) &&
      (std::fabs(a.outline().width - b.outline().width) > 1e-3f ||
       std::fabs(a.outline().offset - b.outline().offset) > 1e-3f)) {
    return true;
  }
  if ((props & kTransBoxShadow) && a.box_shadow != b.box_shadow) return true;
  return false;
}

std::string_view trim_sv(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  return sv;
}

std::string to_lower_ascii(std::string_view sv) {
  std::string out(sv);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

bool parse_float_sv(std::string_view sv, float& out) noexcept {
  sv = trim_sv(sv);
  if (sv.empty()) return false;
  auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
  return ec == std::errc{} && ptr == sv.data() + sv.size() && std::isfinite(out);
}

// Splits a comma-separated list while respecting nested parentheses (e.g. rgba(0, 0, 0, 0.5)).
std::vector<std::string_view> split_top_level_commas(std::string_view body) {
  std::vector<std::string_view> parts;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i < body.size(); ++i) {
    char c = body[i];
    if (c == '(') {
      ++depth;
    } else if (c == ')') {
      depth = std::max(0, depth - 1);
    } else if (c == ',' && depth == 0) {
      parts.push_back(trim_sv(body.substr(start, i - start)));
      start = i + 1;
    }
  }
  if (start <= body.size()) {
    auto tail = trim_sv(body.substr(start));
    if (!tail.empty()) parts.push_back(tail);
  }
  return parts;
}

std::optional<float> parse_gradient_direction(std::string_view token) {
  std::string low = to_lower_ascii(trim_sv(token));
  if (low.empty()) return std::nullopt;
  if (low.ends_with("deg")) {
    float v = 0.0f;
    if (parse_float_sv(std::string_view(low).substr(0, low.size() - 3), v)) return v;
    return std::nullopt;
  }
  if (low.ends_with("rad")) {
    float v = 0.0f;
    if (parse_float_sv(std::string_view(low).substr(0, low.size() - 3), v)) {
      return v * (180.0f / std::numbers::pi_v<float>);
    }
    return std::nullopt;
  }
  if (low.ends_with("turn")) {
    float v = 0.0f;
    if (parse_float_sv(std::string_view(low).substr(0, low.size() - 4), v)) {
      return v * 360.0f;
    }
    return std::nullopt;
  }
  if (low.starts_with("to ")) {
    std::string_view rest = trim_sv(std::string_view(low).substr(3));
    if (rest == "top") return 0.0f;
    if (rest == "right") return 90.0f;
    if (rest == "bottom") return 180.0f;
    if (rest == "left") return 270.0f;
    if (rest == "top right" || rest == "right top") return 45.0f;
    if (rest == "bottom right" || rest == "right bottom") return 135.0f;
    if (rest == "bottom left" || rest == "left bottom") return 225.0f;
    if (rest == "top left" || rest == "left top") return 315.0f;
  }
  return std::nullopt;
}

}  // namespace

std::optional<LinearGradient> LinearGradient::parse(std::string_view input) {
  input = trim_sv(input);
  if (input.empty()) return std::nullopt;

  // Match case-insensitively on prefix "linear-gradient(" and trailing ")".
  constexpr std::string_view kPrefix = "linear-gradient(";
  if (input.size() <= kPrefix.size() + 1 || input.back() != ')') return std::nullopt;
  if (to_lower_ascii(input.substr(0, kPrefix.size())) != kPrefix) return std::nullopt;

  std::string_view body = input.substr(kPrefix.size(), input.size() - kPrefix.size() - 1);
  auto parts = split_top_level_commas(body);
  if (parts.size() < 2) return std::nullopt;

  LinearGradient grad;
  size_t idx = 0;
  if (auto dir = parse_gradient_direction(parts[0])) {
    grad.angle_deg = *dir;
    idx = 1;
  }
  if (parts.size() - idx < 2) return std::nullopt;

  struct RawStop {
    Color color;
    std::optional<float> offset;
  };
  std::vector<RawStop> raw;
  raw.reserve(parts.size() - idx);

  for (size_t i = idx; i < parts.size(); ++i) {
    std::string_view part = trim_sv(parts[i]);
    if (part.empty()) return std::nullopt;

    // Separate color token from optional trailing position token (respecting parens in rgba(...)).
    int depth = 0;
    size_t split_pos = std::string_view::npos;
    for (size_t j = 0; j < part.size(); ++j) {
      char c = part[j];
      if (c == '(') {
        ++depth;
      } else if (c == ')') {
        depth = std::max(0, depth - 1);
      } else if (depth == 0 && std::isspace(static_cast<unsigned char>(c))) {
        split_pos = j;
        break;
      }
    }

    std::string_view color_sv = (split_pos == std::string_view::npos) ? part : part.substr(0, split_pos);
    auto col = Color::parse(color_sv);
    if (!col.has_value()) return std::nullopt;

    std::optional<float> pos;
    if (split_pos != std::string_view::npos) {
      std::string_view pos_sv = trim_sv(part.substr(split_pos));
      if (!pos_sv.empty()) {
        // Take first whitespace-delimited stop position if CSS double-stop syntax is passed.
        size_t sp = pos_sv.find_first_of(" \t");
        if (sp != std::string_view::npos) pos_sv = pos_sv.substr(0, sp);
        if (pos_sv.ends_with('%')) {
          float pct = 0.0f;
          if (!parse_float_sv(pos_sv.substr(0, pos_sv.size() - 1), pct)) return std::nullopt;
          pos = std::clamp(pct / 100.0f, 0.0f, 1.0f);
        } else {
          float v = 0.0f;
          if (!parse_float_sv(pos_sv, v)) return std::nullopt;
          pos = std::clamp(v, 0.0f, 1.0f);
        }
      }
    }
    raw.push_back(RawStop{*col, pos});
  }

  // Distribute missing stop positions linearly per CSS Image Values Level 3.
  if (!raw.front().offset.has_value()) raw.front().offset = 0.0f;
  if (!raw.back().offset.has_value()) raw.back().offset = 1.0f;

  size_t i = 0;
  while (i < raw.size()) {
    if (raw[i].offset.has_value()) {
      ++i;
      continue;
    }
    size_t start_known = i - 1;
    size_t end_known = i + 1;
    while (end_known < raw.size() && !raw[end_known].offset.has_value()) {
      ++end_known;
    }
    float a = *raw[start_known].offset;
    float b = *raw[end_known].offset;
    float span = static_cast<float>(end_known - start_known);
    for (size_t k = start_known + 1; k < end_known; ++k) {
      raw[k].offset = a + (b - a) * (static_cast<float>(k - start_known) / span);
    }
    i = end_known + 1;
  }

  grad.stops.reserve(raw.size());
  float max_seen = 0.0f;
  for (const auto& rs : raw) {
    max_seen = std::max(max_seen, *rs.offset);
    grad.stops.push_back(GradientStop{max_seen, rs.color});
  }
  return grad;
}

void StyleTransitionState::reset(const ViewStyle& style) noexcept {
  initialized_ = true;
  running_ = false;
  from_ = style;
  target_ = style;
  current_ = style;
  spec_ = style.transition();
  start_ms_ = 0.0;
}

bool StyleTransitionState::set_target(const ViewStyle& target, double now_ms) {
  if (!initialized_) {
    reset(target);
    return false;
  }

  // If a transition is already running, advance `current_` to `now_ms` first so retargeting
  // smoothly begins from where the view visually is right now.
  if (running_) {
    evaluate_at(now_ms);
  }

  const StyleTransition& spec = target.transition();
  if (target == target_ && (!running_ || !spec.active())) {
    if (!spec.active()) {
      current_ = target;
      running_ = false;
    }
    return running_;
  }

  if (!spec.active() || !transitioned_props_differ(current_, target, spec.props)) {
    from_ = target;
    target_ = target;
    current_ = target;
    spec_ = spec;
    running_ = false;
    return false;
  }

  from_ = current_;
  target_ = target;
  spec_ = spec;
  start_ms_ = now_ms;
  running_ = true;

  // Snap non-transitioned visual properties immediately onto `current_`.
  evaluate_at(now_ms);
  return running_;
}

bool StyleTransitionState::step(double now_ms) {
  if (!running_) return false;
  ViewStyle prev = current_;
  evaluate_at(now_ms);
  return !(prev == current_) || !running_;
}

void StyleTransitionState::evaluate_at(double now_ms) {
  if (!running_) return;

  double elapsed = now_ms - start_ms_ - static_cast<double>(spec_.delay_ms);
  if (elapsed >= static_cast<double>(spec_.duration_ms)) {
    current_ = target_;
    running_ = false;
    return;
  }

  double u = (elapsed <= 0.0 || spec_.duration_ms <= 0.0f)
                 ? 0.0
                 : std::clamp(elapsed / static_cast<double>(spec_.duration_ms), 0.0, 1.0);
  float t = static_cast<float>(eval_easing(spec_.easing, u));

  // Start from target so all non-transitioned fields (cursor, overflow, gradient, border_widths,
  // focusable, etc.) apply immediately without waiting for the transition.
  ViewStyle out = target_;
  const uint32_t props = spec_.props;

  if (props & kTransBackgroundColor) {
    out.background_color = lerp_color(from_.background_color, target_.background_color, t);
  }
  if (props & kTransBorderColor) {
    out.border_colors = lerp_border_colors(from_.border_colors, target_.border_colors, t);
  }
  if (props & kTransBorderRadius) {
    out.border_radii = lerp_border_radii(from_.border_radii, target_.border_radii, t);
  }
  if (props & kTransOpacity) {
    out.opacity = std::clamp(lerpf(from_.opacity, target_.opacity, t), 0.0f, 1.0f);
  }
  if (props & (kTransOutlineColor | kTransOutlineWidth)) {
    const Outline& fo = from_.outline();
    const Outline& to = target_.outline();
    Outline next_o = to;
    if (props & kTransOutlineColor) {
      next_o.color = lerp_color(fo.color, to.color, t);
    }
    if (props & kTransOutlineWidth) {
      next_o.width = std::max(0.0f, lerpf(fo.width, to.width, t));
      next_o.offset = lerpf(fo.offset, to.offset, t);
    }
    if (next_o != to) {
      out.ensure_extra().outline = next_o;
    }
  }
  if (props & kTransBoxShadow) {
    out.box_shadow = lerp_box_shadow(from_.box_shadow, target_.box_shadow, t);
  }

  current_ = std::move(out);
}

void FrameTransitionState::reset(const Bounds& frame) noexcept {
  initialized_ = true;
  running_ = false;
  from_ = frame;
  target_ = frame;
  current_ = frame;
  spec_ = LayoutAnimationConfig{};
  start_ms_ = 0.0;
}

bool FrameTransitionState::set_target(const Bounds& target,
                                      const LayoutAnimationConfig& spec,
                                      double now_ms) {
  if (!initialized_) {
    reset(target);
    return false;
  }

  if (running_) {
    evaluate_at(now_ms);
  }

  if (!spec.active() || current_.approx_equal(target, 0.25f)) {
    from_ = target;
    target_ = target;
    current_ = target;
    spec_ = spec;
    running_ = false;
    return false;
  }

  if (running_ && target_.approx_equal(target, 0.25f)) {
    return true;
  }

  from_ = current_;
  target_ = target;
  spec_ = spec;
  start_ms_ = now_ms;
  running_ = true;
  evaluate_at(now_ms);
  return running_;
}

bool FrameTransitionState::step(double now_ms) {
  if (!running_) return false;
  Bounds prev = current_;
  evaluate_at(now_ms);
  return !prev.approx_equal(current_, 0.05f) || !running_;
}

void FrameTransitionState::evaluate_at(double now_ms) {
  if (!running_) return;
  double elapsed = now_ms - start_ms_;
  if (elapsed >= static_cast<double>(spec_.duration_ms) || spec_.duration_ms <= 0.0f) {
    current_ = target_;
    running_ = false;
    return;
  }
  double u = std::clamp(elapsed / static_cast<double>(spec_.duration_ms), 0.0, 1.0);
  float t = static_cast<float>(eval_easing(spec_.easing, u));
  current_ = Bounds{
      lerpf(from_.x, target_.x, t),
      lerpf(from_.y, target_.y, t),
      std::max(0.0f, lerpf(from_.width, target_.width, t)),
      std::max(0.0f, lerpf(from_.height, target_.height, t)),
  };
}

}  // namespace cppsh
