#include "cppsh/core/transition.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <optional>
#include <unordered_map>

using namespace cppsh;

namespace {

std::optional<ViewStyle> latest_style_for(const MountBatch& batch, NodeId id) {
  std::optional<ViewStyle> out;
  for (const auto& item : batch.items) {
    if (const auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->id == id) out = st->style;
    }
  }
  return out;
}

bool approx(float a, float b, float eps = 0.02f) {
  return std::fabs(a - b) <= eps;
}

}  // namespace

TEST_CASE("LinearGradient::parse handles angles, directions, rgba stops, and auto distribution") {
  auto g1 = LinearGradient::parse("linear-gradient(to right, #ff0000, #0000ff)");
  REQUIRE(g1.has_value());
  CHECK(approx(g1->angle_deg, 90.0f));
  REQUIRE(g1->stops.size() == 2);
  CHECK(approx(g1->stops[0].offset, 0.0f));
  CHECK(approx(g1->stops[0].color.r, 1.0f));
  CHECK(approx(g1->stops[1].offset, 1.0f));
  CHECK(approx(g1->stops[1].color.b, 1.0f));

  auto g2 = LinearGradient::parse(
      "linear-gradient(180deg, rgba(13, 17, 23, 0), rgba(13, 17, 23, 0.5), #0d1117 100%)");
  REQUIRE(g2.has_value());
  CHECK(approx(g2->angle_deg, 180.0f));
  REQUIRE(g2->stops.size() == 3);
  CHECK(approx(g2->stops[0].offset, 0.0f));
  CHECK(approx(g2->stops[0].color.a, 0.0f));
  CHECK(approx(g2->stops[1].offset, 0.5f));
  CHECK(approx(g2->stops[1].color.a, 0.5f));
  CHECK(approx(g2->stops[2].offset, 1.0f));
  CHECK(approx(g2->stops[2].color.a, 1.0f));

  auto g3 = LinearGradient::parse("linear-gradient(0.25turn, black 10%, white 90%)");
  REQUIRE(g3.has_value());
  CHECK(approx(g3->angle_deg, 90.0f));
  CHECK(approx(g3->stops[0].offset, 0.1f));
  CHECK(approx(g3->stops[1].offset, 0.9f));

  CHECK_FALSE(LinearGradient::parse("none").has_value());
  CHECK_FALSE(LinearGradient::parse("linear-gradient(#fff)").has_value());
  CHECK_FALSE(LinearGradient::parse("radial-gradient(#fff, #000)").has_value());
}

TEST_CASE("StyleTransitionState interpolates visual props smoothly and retargets mid-flight") {
  StyleTransitionState tr;

  ViewStyle initial;
  initial.background_color = Color::rgba(0.0f, 0.0f, 0.0f, 1.0f);
  initial.opacity = 1.0f;
  initial.ensure_extra().outline = Outline{0.0f, Color::transparent(), 0.0f};
  initial.ensure_extra().transition = StyleTransition{
      kTransBackgroundColor | kTransOpacity | kTransOutlineColor | kTransOutlineWidth,
      200.0f,
      0.0f,
      EasingKind::Linear,
  };

  // First set_target seeds immediately without animating.
  CHECK_FALSE(tr.set_target(initial, 1000.0));
  CHECK_FALSE(tr.is_running());
  CHECK(tr.current().background_color == initial.background_color);

  ViewStyle hovered = initial;
  hovered.background_color = Color::rgba(1.0f, 0.0f, 0.0f, 1.0f);
  hovered.opacity = 0.5f;
  hovered.ensure_extra().outline = Outline{2.0f, Color::rgba(0.2f, 0.5f, 1.0f, 1.0f), 2.0f};
  hovered.cursor = Cursor::Pointer;  // Non-transitioned prop must snap immediately.

  CHECK(tr.set_target(hovered, 1000.0));
  CHECK(tr.is_running());
  CHECK(tr.current().cursor == Cursor::Pointer);
  CHECK(approx(tr.current().background_color.r, 0.0f));

  // Halfway through 200ms linear transition.
  CHECK(tr.step(1100.0));
  CHECK(tr.is_running());
  CHECK(approx(tr.current().background_color.r, 0.5f));
  CHECK(approx(tr.current().opacity, 0.75f));
  CHECK(approx(tr.current().outline().width, 1.0f));
  CHECK(approx(tr.current().outline().offset, 1.0f));
  // Premultiplied alpha: transitioning from transparent -> (0.2, 0.5, 1.0, 1.0) keeps pure hue!
  CHECK(approx(tr.current().outline().color.r, 0.2f));
  CHECK(approx(tr.current().outline().color.g, 0.5f));
  CHECK(approx(tr.current().outline().color.b, 1.0f));
  CHECK(approx(tr.current().outline().color.a, 0.5f));

  // Retarget mid-flight back to `initial` at t=1100ms (starts from r=0.5, opacity=0.75).
  CHECK(tr.set_target(initial, 1100.0));
  CHECK(approx(tr.current().background_color.r, 0.5f));
  CHECK(tr.step(1200.0));
  CHECK(approx(tr.current().background_color.r, 0.25f));
  CHECK(approx(tr.current().opacity, 0.875f));

  // Completes at t=1300ms.
  CHECK(tr.step(1300.0));
  CHECK_FALSE(tr.is_running());
  CHECK(tr.current().background_color == initial.background_color);
  CHECK(approx(tr.current().opacity, 1.0f));
  CHECK(approx(tr.current().outline().width, 0.0f));
}

TEST_CASE("Slice 2 style decoding: outline, backgroundImage gradient, transition shorthand, and tabular-nums") {
  constexpr const char* kJs = R"js(
import { mount } from "cppsh";
import { element, prop, append } from "cppsh:rt";

mount(() => {
  const root = element("view");
  prop(root, "style", {
    width: 320,
    height: 200,
    backgroundImage: "linear-gradient(to bottom, rgba(0,0,0,0), #112233)",
    outlineWidth: 2,
    outlineColor: "#3b82f6",
    outlineOffset: 1,
    pointerEvents: "none",
    transition: "background-color 150ms ease-out 10ms",
  });

  const num = element("text");
  prop(num, "style", {
    fontSize: 13,
    fontVariant: "tabular-nums",
    color: "#ffffff",
  });
  append(num, "1,234.56");
  append(root, num);
  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{320.0f, 200.0f});
  auto init = engine.load_module(kJs, "slice2_styles.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId root_view = kInvalidNodeId;
  NodeId text_node = kInvalidNodeId;
  std::optional<ViewStyle> root_style;
  std::shared_ptr<const PreparedText> prepared;

  for (const auto& item : init.batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::View && root_view == kInvalidNodeId) root_view = cv->id;
      if (cv->kind == ViewKind::Text && text_node == kInvalidNodeId) text_node = cv->id;
    } else if (const auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->id == root_view) root_style = st->style;
    } else if (const auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->id == text_node) prepared = tl->layout;
    }
  }

  REQUIRE(root_style.has_value());
  REQUIRE(root_style->background_gradient() != nullptr);
  CHECK(approx(root_style->background_gradient()->angle_deg, 180.0f));
  CHECK(root_style->background_gradient()->stops.size() == 2);

  CHECK(approx(root_style->outline().width, 2.0f));
  CHECK(approx(root_style->outline().offset, 1.0f));
  CHECK(root_style->outline().visible());
  CHECK(root_style->pointer_events_none);

  CHECK(root_style->transition().active());
  CHECK((root_style->transition().props & kTransBackgroundColor) != 0);
  CHECK(approx(root_style->transition().duration_ms, 150.0f));
  CHECK(approx(root_style->transition().delay_ms, 10.0f));
  CHECK(root_style->transition().easing == EasingKind::EaseOut);

  REQUIRE(prepared != nullptr);
  REQUIRE(prepared->content.spans.size() == 1);
  CHECK(prepared->content.spans[0].style.font_variant == FontVariant::TabularNums);
  CHECK(prepared->has_shaped_runs);
}

TEST_CASE("focusWithinStyle and focusVisibleStyle track ancestor focus and keyboard vs pointer modality") {
  constexpr const char* kJs = R"js(
import { mount } from "cppsh";
import { element, prop, append } from "cppsh:rt";

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 200, gap: 8 });

  const card = element("view");
  prop(card, "style", {
    width: 280,
    height: 80,
    borderWidth: 1,
    borderColor: "#333333",
    transitionDuration: 120,
  });
  prop(card, "focusWithinStyle", {
    borderColor: "#3b82f6",
  });

  const btn = element("view");
  prop(btn, "style", {
    width: 100,
    height: 30,
    focusable: true,
    backgroundColor: "#222222",
  });
  prop(btn, "focusStyle", {
    backgroundColor: "#444444",
  });
  prop(btn, "focusVisibleStyle", {
    outlineWidth: 2,
    outlineColor: "#60a5fa",
    outlineOffset: 1,
  });

  const inp = element("input");
  prop(inp, "style", {
    width: 200,
    height: 30,
  });
  prop(inp, "focusVisibleStyle", {
    outlineWidth: 2,
    outlineColor: "#22c55e",
  });

  append(card, btn);
  append(card, inp);
  append(root, card);
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{320.0f, 200.0f});
  auto init = engine.load_module(kJs, "focus_states.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> views;
  NodeId inp_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::View) views.push_back(cv->id);
      if (cv->kind == ViewKind::Input) inp_id = cv->id;
    }
  }
  REQUIRE(views.size() == 3);  // root, card, btn
  NodeId card_id = views[1];
  NodeId btn_id = views[2];
  REQUIRE(inp_id != kInvalidNodeId);

  // 1. Tab (keyboard navigation) focuses `btn` -> card gets focusWithinStyle, btn gets focusStyle + focusVisibleStyle!
  auto tab1 = engine.dispatch_key_down(kInvalidNodeId, KeyEvent{"Tab", false, false, false, false, false});
  REQUIRE(tab1.js.ok);

  auto card_s1 = latest_style_for(tab1.batch, card_id);
  REQUIRE(card_s1.has_value());
  CHECK(card_s1->border_colors.top == *Color::parse("#3b82f6"));
  CHECK(card_s1->transition().active());

  auto btn_s1 = latest_style_for(tab1.batch, btn_id);
  REQUIRE(btn_s1.has_value());
  CHECK(btn_s1->background_color == *Color::parse("#444444"));
  CHECK(approx(btn_s1->outline().width, 2.0f));
  CHECK(btn_s1->outline().color == *Color::parse("#60a5fa"));

  // 2. Pointer press then focus `btn` -> focusStyle applies, focusVisibleStyle does NOT apply!
  auto blur1 = engine.dispatch_blur(btn_id);
  REQUIRE(blur1.js.ok);
  auto card_blur = latest_style_for(blur1.batch, card_id);
  REQUIRE(card_blur.has_value());
  CHECK(card_blur->border_colors.top == *Color::parse("#333333"));

  auto pd = engine.dispatch_pointer_down(btn_id, PointerEvent{10, 10, 10, 10, 0, 1});
  REQUIRE(pd.js.ok);
  auto foc_ptr = engine.dispatch_focus(btn_id);
  REQUIRE(foc_ptr.js.ok);
  auto btn_ptr = latest_style_for(foc_ptr.batch, btn_id);
  REQUIRE(btn_ptr.has_value());
  CHECK(btn_ptr->background_color == *Color::parse("#444444"));
  CHECK_FALSE(btn_ptr->outline().visible());  // Pointer focus suppresses focusVisibleStyle on View!

  // 3. Pointer click on `<Input>` activates card's focusWithinStyle AND Input's focusVisibleStyle!
  auto pd_inp = engine.dispatch_pointer_down(inp_id, PointerEvent{10, 10, 10, 10, 0, 1});
  REQUIRE(pd_inp.js.ok);
  auto inp_s = latest_style_for(pd_inp.batch, inp_id);
  REQUIRE(inp_s.has_value());
  CHECK(inp_s->outline().visible());
  CHECK(inp_s->outline().color == *Color::parse("#22c55e"));
}
