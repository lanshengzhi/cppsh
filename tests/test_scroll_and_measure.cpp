#include "cppsh/engine/engine.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <optional>
#include <string>

using namespace cppsh;

namespace {

std::optional<MountSetScrollOffset> last_scroll_offset(const MountBatch& batch, NodeId id) {
  std::optional<MountSetScrollOffset> out;
  for (const auto& item : batch.items) {
    if (const auto* sc = std::get_if<MountSetScrollOffset>(&item)) {
      if (sc->id == id) out = *sc;
    }
  }
  return out;
}

std::string find_text_starting_with(const MountBatch& batch, std::string_view prefix) {
  std::string out;
  for (const auto& item : batch.items) {
    if (const auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout) {
        std::string s = tx->layout->content.plain_text();
        if (s.starts_with(prefix)) out = std::move(s);
      }
    }
  }
  return out;
}

}  // namespace

TEST_CASE("ScrollEvent carries contentWidth/contentHeight and ElementHandle.measure() reflects scroll") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, insert, append } from "cppsh:rt";

const status = signal("init");
let scrollRef = null;
let childRef = null;

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 240, padding: 10 });

  const out = element("text");
  insert(out, () => status());
  append(root, out);

  const sc = element("scroll");
  prop(sc, "style", { width: 300, height: 100 });
  prop(sc, "smoothWheel", false);
  prop(sc, "ref", (el) => { scrollRef = el; });
  prop(sc, "onScroll", (ev) => {
    status.set(
      `SCR:${Math.round(ev.x)},${Math.round(ev.y)}|` +
      `VP:${Math.round(ev.viewportWidth)}x${Math.round(ev.viewportHeight)}|` +
      `CNT:${Math.round(ev.contentWidth)}x${Math.round(ev.contentHeight)}`
    );
  });

  const spacer = element("view");
  prop(spacer, "style", { width: 300, height: 600, paddingTop: 120, paddingLeft: 16 });
  const box = element("view");
  prop(box, "style", { width: 80, height: 40 });
  prop(box, "ref", (el) => { childRef = el; });
  append(spacer, box);
  append(sc, spacer);
  append(root, sc);

  const btnMeasure = element("view");
  prop(btnMeasure, "onPress", () => {
    const m = childRef.measure();
    status.set(
      `MEAS:${Math.round(m.bounds.x)},${Math.round(m.bounds.y)},${Math.round(m.bounds.width)}x${Math.round(m.bounds.height)}|` +
      `PAGE:${Math.round(m.pagePosition.x)},${Math.round(m.pagePosition.y)}|` +
      `FLAT:${Math.round(m.pageX)},${Math.round(m.pageY)}`
    );
  });
  append(root, btnMeasure);

  const btnScrollTo = element("view");
  prop(btnScrollTo, "onPress", () => {
    scrollRef.scrollTo({ y: 200, animated: true });
  });
  append(root, btnScrollTo);

  const btnScrollEnd = element("view");
  prop(btnScrollEnd, "onPress", () => {
    scrollRef.scrollToEnd({ animated: false });
  });
  append(root, btnScrollEnd);

  return root;
});
)js";

  HeadlessEngine engine(std::make_shared<FallbackTextEngine>(), Size{320.0f, 240.0f});
  auto init = engine.load_module(kBundle, "scroll_measure.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  // Locate scroll node and button nodes from initial mount batch.
  NodeId scroll_id = kInvalidNodeId;
  std::vector<NodeId> press_buttons;
  bool saw_smooth_false = false;
  for (const auto& item : init.batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::Scroll) scroll_id = cv->id;
    } else if (const auto* sc = std::get_if<MountSetScrollConfig>(&item)) {
      if (sc->id == scroll_id && !sc->config.smooth_wheel) saw_smooth_false = true;
    } else if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) press_buttons.push_back(em->id);
    }
  }
  REQUIRE(scroll_id != kInvalidNodeId);
  CHECK(saw_smooth_false);
  REQUIRE(press_buttons.size() == 3);
  NodeId btn_measure = press_buttons[0];
  NodeId btn_scroll_to = press_buttons[1];
  NodeId btn_scroll_end = press_buttons[2];

  // 1. ScrollEvent backfills contentWidth/contentHeight from Core when caller omits them.
  auto scr_turn = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, 50.0f, 300.0f, 100.0f});
  REQUIRE_MESSAGE(scr_turn.js.ok, scr_turn.js.error);
  CHECK(find_text_starting_with(scr_turn.batch, "SCR:") == "SCR:0,50|VP:300x100|CNT:300x600");

  // 2. measure() reflects bounds and scroll-adjusted pagePosition.
  auto meas_turn = engine.dispatch_press(btn_measure);
  REQUIRE_MESSAGE(meas_turn.js.ok, meas_turn.js.error);
  std::string meas = find_text_starting_with(meas_turn.batch, "MEAS:");
  CHECK(meas.find("MEAS:16,120,80x40|") == 0);
  // pageX = root padding(10) + box x(16) = 26
  CHECK(meas.find("|PAGE:26,") != std::string::npos);
  CHECK(meas.find("|FLAT:26,") != std::string::npos);

  // 3. scrollTo({ y: 200, animated: true }) emits animated MountSetScrollOffset.
  auto st_turn = engine.dispatch_press(btn_scroll_to);
  REQUIRE_MESSAGE(st_turn.js.ok, st_turn.js.error);
  auto sc_off = last_scroll_offset(st_turn.batch, scroll_id);
  REQUIRE(sc_off.has_value());
  CHECK(sc_off->offset.y == doctest::Approx(200.0f));
  CHECK(sc_off->animated == true);

  // 4. scrollToEnd({ animated: false }) jumps to contentHeight - viewportHeight = 500.
  auto end_turn = engine.dispatch_press(btn_scroll_end);
  REQUIRE_MESSAGE(end_turn.js.ok, end_turn.js.error);
  auto end_off = last_scroll_offset(end_turn.batch, scroll_id);
  REQUIRE(end_off.has_value());
  CHECK(end_off->offset.y == doctest::Approx(500.0f));
  CHECK(end_off->animated == false);
}

TEST_CASE("Fixed-height and variable-height <List> scrollTo, scrollToEnd, and scrollToIndex") {
  constexpr const char* kListBundle = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, bindProp, insert, append } from "cppsh:rt";

const rows = [];
for (let i = 0; i < 60; i++) {
  rows.push({ id: `r-${i}`, idx: i, tall: i % 3 === 0 });
}

let fixedRef = null;
let varRef = null;

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 420 });

  const fixedList = List({
    data: rows,
    itemHeight: 40,
    estimatedViewportHeight: 200,
    overscan: 2,
    style: { width: 400, height: 200 },
    ref: (el) => { fixedRef = el; },
    renderItem: (item) => {
      const row = element("view");
      prop(row, "style", { height: 40 });
      const t = element("text");
      insert(t, () => `FIXED:${item().idx}`);
      append(row, t);
      return row;
    },
  });
  append(root, fixedList);

  const varList = List({
    data: rows,
    estimatedItemHeight: 40,
    estimatedViewportHeight: 200,
    stickToBottom: true,
    overscan: 2,
    style: { width: 400, height: 200 },
    ref: (el) => { varRef = el; },
    key: (r) => r.id,
    renderItem: (item) => {
      const row = element("view");
      bindProp(row, "style", () => ({ height: item().tall ? 80 : 30 }));
      const t = element("text");
      insert(t, () => `VAR:${item().idx}`);
      append(row, t);
      return row;
    },
  });
  append(root, varList);

  const btnFixedCenter = element("view");
  prop(btnFixedCenter, "onPress", () => {
    fixedRef.scrollToIndex({ index: 30, align: "center", animated: true });
  });
  append(root, btnFixedCenter);

  const btnFixedEnd = element("view");
  prop(btnFixedEnd, "onPress", () => {
    fixedRef.scrollToEnd({ animated: false });
  });
  append(root, btnFixedEnd);

  const btnVarIdx = element("view");
  prop(btnVarIdx, "onPress", () => {
    varRef.scrollToIndex({ index: 10, align: "start", animated: true });
  });
  append(root, btnVarIdx);

  const btnVarEnd = element("view");
  prop(btnVarEnd, "onPress", () => {
    varRef.scrollToEnd({ animated: true });
  });
  append(root, btnVarEnd);

  return root;
});
)js";

  HeadlessEngine engine(std::make_shared<FallbackTextEngine>(), Size{400.0f, 420.0f});
  auto init = engine.load_module(kListBundle, "list_nav.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> scroll_ids;
  std::vector<NodeId> buttons;
  for (const auto& item : init.batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::Scroll) scroll_ids.push_back(cv->id);
    } else if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) buttons.push_back(em->id);
    }
  }
  REQUIRE(scroll_ids.size() == 2);
  REQUIRE(buttons.size() == 4);
  NodeId fixed_scroll = scroll_ids[0];
  NodeId var_scroll = scroll_ids[1];

  // Fixed-height scrollToIndex({ index: 30, align: "center", animated: true }):
  // item_top = 30*40 = 1200, viewport = 200, item_h = 40 -> target_y = 1200 - (200 - 40)*0.5 = 1120.
  auto t1 = engine.dispatch_press(buttons[0]);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  auto off1 = last_scroll_offset(t1.batch, fixed_scroll);
  REQUIRE(off1.has_value());
  CHECK(off1->offset.y == doctest::Approx(1120.0f));
  CHECK(off1->animated == true);
  // Target row 30 must be materialized in the recycled slot window!
  bool saw_fixed_30 = false;
  for (const auto& item : t1.batch.items) {
    if (const auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && tx->layout->content.plain_text() == "FIXED:30") saw_fixed_30 = true;
    }
  }
  CHECK(saw_fixed_30);

  // Fixed-height scrollToEnd: total = 60*40 = 2400 -> max_y = 2200.
  auto t2 = engine.dispatch_press(buttons[1]);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  auto off2 = last_scroll_offset(t2.batch, fixed_scroll);
  REQUIRE(off2.has_value());
  CHECK(off2->offset.y == doctest::Approx(2200.0f));
  CHECK(off2->animated == false);

  // Variable-height scrollToIndex({ index: 10, align: "start", animated: true }):
  // Unpins stickToBottom, mounts row 10, and emits animated scroll offset.
  auto t3 = engine.dispatch_press(buttons[2]);
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  auto off3 = last_scroll_offset(t3.batch, var_scroll);
  REQUIRE(off3.has_value());
  CHECK(off3->offset.y > 100.0f);
  CHECK(off3->offset.y < 1500.0f);
  bool saw_var_10 = false;
  for (const auto& item : t3.batch.items) {
    if (const auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && tx->layout->content.plain_text() == "VAR:10") saw_var_10 = true;
    }
  }
  CHECK(saw_var_10);

  // Variable-height scrollToEnd({ animated: true }): returns to bottom and re-mounts last row 59.
  auto t4 = engine.dispatch_press(buttons[3]);
  REQUIRE_MESSAGE(t4.js.ok, t4.js.error);
  auto off4 = last_scroll_offset(t4.batch, var_scroll);
  REQUIRE(off4.has_value());
  CHECK(off4->offset.y > 1800.0f);
  bool saw_var_59 = false;
  for (const auto& item : t4.batch.items) {
    if (const auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && tx->layout->content.plain_text() == "VAR:59") saw_var_59 = true;
    }
  }
  CHECK(saw_var_59);
}
