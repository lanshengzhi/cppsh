#include "cppsh/core/animation.hpp"

#include <doctest/doctest.h>

using namespace cppsh;

TEST_CASE("Animator: timing driver with easing and interpolation") {
  Animator anim;
  anim.apply(AnimOpCreate{1, 0.0});
  anim.apply(AnimOpBind{1, 10, AnimProp::TranslateX, InterpolateRange{0.0, 1.0, 0.0, 100.0, true}});
  anim.apply(AnimOpBind{1, 10, AnimProp::Opacity, std::nullopt});
  anim.apply(AnimOpStartTiming{1, 1.0, 200.0, EasingKind::Linear});

  CHECK(anim.has_active_animations());

  auto u1 = anim.step(0.1);  // 100ms / 200ms = 0.5
  REQUIRE(u1.size() == 1);
  CHECK(u1[0].node_id == 10);
  CHECK(u1[0].transform.translate_x == doctest::Approx(50.0f));
  REQUIRE(u1[0].transform.opacity.has_value());
  CHECK(*u1[0].transform.opacity == doctest::Approx(0.5f));
  CHECK(anim.has_active_animations());

  auto u2 = anim.step(0.1);  // 200ms / 200ms = 1.0 -> settles!
  REQUIRE(u2.size() == 1);
  CHECK(u2[0].transform.translate_x == doctest::Approx(100.0f));
  CHECK(*u2[0].transform.opacity == doctest::Approx(1.0f));
  CHECK_FALSE(anim.has_active_animations());
}

TEST_CASE("Animator: spring physics converges and settles") {
  Animator anim;
  anim.apply(AnimOpCreate{1, 0.0});
  anim.apply(AnimOpBind{1, 20, AnimProp::Scale, InterpolateRange{0.0, 1.0, 1.0, 2.0, false}});
  anim.apply(AnimOpStartSpring{1, 1.0, 200.0, 22.0, 1.0});

  CHECK(anim.has_active_animations());

  for (int i = 0; i < 180 && anim.has_active_animations(); ++i) {
    anim.step(1.0 / 60.0);
  }

  CHECK_FALSE(anim.has_active_animations());
  REQUIRE(anim.value_of(1).has_value());
  CHECK(*anim.value_of(1) == doctest::Approx(1.0));
}
