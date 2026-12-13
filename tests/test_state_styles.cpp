#include "cppsh/core/core.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

using namespace cppsh;
using cppsh::linux_platform::PangoTextEngine;

namespace {

struct BatchStats {
  int frames = 0;
  int styles = 0;
  int texts = 0;
  ViewStyle last_style{};
  bool has_style = false;
};

BatchStats inspect(const MountBatch& batch, NodeId id) {
  BatchStats out;
  for (const auto& item : batch.items) {
    if (std::get_if<MountSetFrame>(&item)) ++out.frames;
    if (auto* st = std::get_if<MountSetViewStyle>(&item); st && st->id == id) {
      ++out.styles;
      out.last_style = st->style;
      out.has_style = true;
    }
    if (auto* tx = std::get_if<MountSetTextLayout>(&item); tx && tx->id == id) ++out.texts;
  }
  return out;
}

constexpr const char* kStateBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const disabled = signal(false);
const hoveredLog = signal(0);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 300, height: 200, padding: 10 });

  const btn = element("view");
  prop(btn, "style", {
    width: 100,
    height: 40,
    backgroundColor: "#111111",
    borderWidth: 1,
    borderColor: "#222222",
  });
  prop(btn, "hoverStyle", { backgroundColor: "#333333", borderColor: "#444444" });
  prop(btn, "activeStyle", { backgroundColor: "#555555" });
  prop(btn, "focusStyle", { backgroundColor: "#777777" });
  prop(btn, "disabledStyle", { backgroundColor: "#999999", opacity: 0.5 });
  bindProp(btn, "disabled", () => disabled());
  prop(btn, "onPress", () => hoveredLog.update((n) => n + 1));
  prop(btn, "onHoverIn", () => hoveredLog.update((n) => n + 100));
  append(root, btn);

  const label = element("text");
  prop(label, "style", { color: "#000000", fontSize: 16 });
  prop(label, "hoverStyle", { color: "#ff0000" });
  append(label, "hello");
  append(btn, label);

  return root;
});
)js";

}  // namespace

TEST_CASE("Native state styles: hover/active/focus/disabled without JS round-trip") {
  HeadlessEngine engine(std::make_shared<PangoTextEngine>(), Size{300.0f, 200.0f});
  auto init = engine.load_module(kStateBundle, "state.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId btn = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) btn = m->id;
    }
  }
  REQUIRE(btn != kInvalidNodeId);

  // Mask must advertise native hover tracking even though JS only registered onHoverIn/onPress.
  bool saw_native_hover = false;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item); m && m->id == btn) {
      saw_native_hover = m->mask.has(EventMask::kNativeHover);
    }
  }
  CHECK(saw_native_hover);

  // 1. Hover in: visual-only update, zero Yoga frames, zero Pango re-layout of parent.
  auto hov = engine.dispatch_native_hover(btn, true);
  auto hs = inspect(hov.batch, btn);
  CHECK(hs.frames == 0);
  CHECK(hs.styles == 1);
  CHECK(hs.last_style.background_color == Color::rgba(0.2f, 0.2f, 0.2f, 1.0f));

  // 2. Press (active): activeStyle overrides hoverStyle.
  PointerEvent pd;
  pd.x = 10.0f;
  pd.y = 10.0f;
  pd.client_x = 20.0f;
  pd.client_y = 20.0f;
  pd.button = 0;
  auto act = engine.dispatch_native_active(btn, true);
  auto as = inspect(act.batch, btn);
  CHECK(as.frames == 0);
  CHECK(as.last_style.background_color == Color::rgba(1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f, 1.0f));

  // 3. Release while still hovered: reverts to hoverStyle.
  auto rel = engine.dispatch_native_active(btn, false);
  CHECK(inspect(rel.batch, btn).last_style.background_color ==
        Color::rgba(0.2f, 0.2f, 0.2f, 1.0f));

  // 4. Leave hover: reverts to base style.
  auto lev = engine.dispatch_native_hover(btn, false);
  CHECK(inspect(lev.batch, btn).last_style.background_color == Color::rgba(1.0f / 15.0f, 1.0f / 15.0f, 1.0f / 15.0f, 1.0f));

  // 5. Focus: focusStyle applies, blur reverts.
  auto foc = engine.dispatch_focus(btn);
  CHECK(inspect(foc.batch, btn).last_style.background_color ==
        Color::rgba(7.0f / 15.0f, 7.0f / 15.0f, 7.0f / 15.0f, 1.0f));
  auto blr = engine.dispatch_blur(btn);
  CHECK(inspect(blr.batch, btn).last_style.background_color ==
        Color::rgba(1.0f / 15.0f, 1.0f / 15.0f, 1.0f / 15.0f, 1.0f));

  // 6. Text hover recolors inline text via Pango recolor (no Yoga layout).
  NodeId label = kInvalidNodeId;
  for (size_t i = 0; i < init.batch.items.size(); ++i) {
    if (auto* tx = std::get_if<MountSetTextLayout>(&init.batch.items[i]); tx) label = tx->id;
  }
  REQUIRE(label != kInvalidNodeId);
  REQUIRE(engine.core().node_wants_hover(label));
  auto thov = engine.dispatch_native_hover(label, true);
  auto ts = inspect(thov.batch, label);
  CHECK(ts.frames == 0);
  CHECK(ts.texts == 1);
  auto tlev = engine.dispatch_native_hover(label, false);
  CHECK(inspect(tlev.batch, label).texts == 1);
}

TEST_CASE("Native state styles: disabled blocks press/focus and overrides hover") {
  HeadlessEngine engine(nullptr, Size{300.0f, 200.0f});
  auto init = engine.load_module(kStateBundle, "state.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId btn = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) btn = m->id;
    }
  }
  REQUIRE(btn != kInvalidNodeId);

  engine.core().set_node_disabled(btn, true);
  auto dis = engine.dispatch_native_hover(btn, true);
  auto ds = inspect(dis.batch, btn);
  CHECK(ds.last_style.background_color == Color::rgba(0.6f, 0.6f, 0.6f, 1.0f));
  CHECK(ds.last_style.opacity == doctest::Approx(0.5f));

  // Press & focus are ignored while disabled.
  auto pr = engine.dispatch_press(btn);
  CHECK(pr.batch.items.empty());
  auto foc = engine.dispatch_focus(btn);
  CHECK(engine.focused_node() == kInvalidNodeId);
  CHECK(inspect(foc.batch, btn).styles == 0);

  engine.core().set_node_disabled(btn, false);
  auto en = engine.dispatch_native_active(btn, false);
  CHECK(inspect(en.batch, btn).last_style.background_color ==
        Color::rgba(0.2f, 0.2f, 0.2f, 1.0f));
}

TEST_CASE("Native state styles: layout-affecting hover triggers Yoga, clearing restores base") {
  Core core;
  core.set_viewport(Size{200.0f, 100.0f});
  Style base;
  base.width = Dimension::points(50.0f);
  base.height = Dimension::points(20.0f);
  core.apply({OpCreateElement{2, Tag::View}, OpInsertChild{kRootNodeId, 2}, OpSetStyle{2, base}});
  auto init = core.commit();
  CHECK(inspect(init, 2).frames == 1);

  auto ss = std::make_shared<StateStyleSet>();
  ss->has_hover = true;
  ss->hover.width = Dimension::points(60.0f);
  core.apply({OpSetStateStyles{2, ss}});
  core.set_node_hovered(2, true);
  auto hov = core.commit();
  CHECK(inspect(hov, 2).frames == 1);
  CHECK(core.node_frame(2)->width == doctest::Approx(60.0f));

  core.set_node_hovered(2, false);
  auto unhov = core.commit();
  CHECK(core.node_frame(2)->width == doctest::Approx(50.0f));

  core.apply({OpSetStateStyles{2, nullptr}});
  auto cleared = core.commit();
  // Only the event-mask update to drop kNativeHover is emitted; no style or frame change.
  REQUIRE(cleared.items.size() == 1);
  CHECK(std::get_if<MountSetEventMask>(&cleared.items[0]) != nullptr);
  CHECK_FALSE(std::get<MountSetEventMask>(cleared.items[0]).mask.has(EventMask::kNativeHover));
  CHECK(core.node_frame(2)->width == doctest::Approx(50.0f));
}

TEST_CASE("Native state styles: clearing hoverStyle to undefined from JS drops kNativeHover") {
  constexpr const char* kClearJs = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const enableHover = signal(true);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 200, height: 100 });
  const btn = element("view");
  prop(btn, "style", { width: 80, height: 30, backgroundColor: "#111111" });
  bindProp(btn, "hoverStyle", () => (enableHover() ? { backgroundColor: "#333333" } : undefined));
  prop(btn, "onPress", () => enableHover.set(false));
  append(root, btn);
  return root;
});
)js";
  HeadlessEngine engine(nullptr, Size{200.0f, 100.0f});
  auto init = engine.load_module(kClearJs, "clear_hover.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId btn = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) {
        btn = m->id;
        CHECK(m->mask.has(EventMask::kNativeHover));
      }
    }
  }
  REQUIRE(btn != kInvalidNodeId);

  auto pressed = engine.dispatch_press(btn);
  REQUIRE_MESSAGE(pressed.js.ok, pressed.js.error);
  bool saw_dropped = false;
  for (const auto& item : pressed.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item); m && m->id == btn) {
      CHECK_FALSE(m->mask.has(EventMask::kNativeHover));
      saw_dropped = true;
    }
  }
  CHECK(saw_dropped);
}
