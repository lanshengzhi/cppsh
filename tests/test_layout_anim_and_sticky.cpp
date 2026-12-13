#include "cppsh/core/transition.hpp"
#include "cppsh/engine/engine.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

using namespace cppsh;

namespace {

bool approx(float a, float b, float eps = 0.5f) {
  return std::fabs(a - b) <= eps;
}

struct StickyTracker {
  std::unordered_map<NodeId, Bounds> frames;
  std::unordered_map<NodeId, std::string> texts;
  std::unordered_map<NodeId, NodeId> parent_of;
  std::unordered_map<NodeId, bool> alive;

  void apply(const MountBatch& batch) {
    for (const auto& item : batch.items) {
      if (const auto* cv = std::get_if<MountCreateView>(&item)) {
        alive[cv->id] = true;
      } else if (const auto* dv = std::get_if<MountDestroyView>(&item)) {
        alive.erase(dv->id);
        frames.erase(dv->id);
        texts.erase(dv->id);
        parent_of.erase(dv->id);
      } else if (const auto* ins = std::get_if<MountInsertView>(&item)) {
        parent_of[ins->child] = ins->parent;
      } else if (const auto* rem = std::get_if<MountRemoveView>(&item)) {
        parent_of.erase(rem->child);
      } else if (const auto* fr = std::get_if<MountSetFrame>(&item)) {
        frames[fr->id] = fr->frame;
      } else if (const auto* tl = std::get_if<MountSetTextLayout>(&item)) {
        if (tl->layout) texts[tl->id] = tl->layout->content.plain_text();
      }
    }
  }

  // Finds all mounted text nodes matching `label` and returns their top-level slot frame Y.
  std::vector<float> slot_ys_for_text(const std::string& label, NodeId spacer_id) const {
    std::vector<float> out;
    for (const auto& [tid, txt] : texts) {
      if (txt != label) continue;
      NodeId cur = tid;
      while (cur != kInvalidNodeId) {
        auto pit = parent_of.find(cur);
        if (pit == parent_of.end()) break;
        if (pit->second == spacer_id) {
          if (auto fit = frames.find(cur); fit != frames.end()) {
            out.push_back(fit->second.y);
          }
          break;
        }
        cur = pit->second;
      }
    }
    return out;
  }
};

}  // namespace

TEST_CASE("FrameTransitionState interpolates Bounds smoothly and retargets mid-flight") {
  FrameTransitionState ft;
  LayoutAnimationConfig cfg{200.0f, EasingKind::Linear};

  Bounds b0{0.0f, 10.0f, 100.0f, 40.0f};
  CHECK_FALSE(ft.set_target(b0, cfg, 1000.0));
  CHECK_FALSE(ft.is_running());
  CHECK(ft.current() == b0);

  Bounds b1{40.0f, 50.0f, 200.0f, 120.0f};
  CHECK(ft.set_target(b1, cfg, 1000.0));
  CHECK(ft.is_running());

  CHECK(ft.step(1100.0));
  CHECK(approx(ft.current().x, 20.0f));
  CHECK(approx(ft.current().y, 30.0f));
  CHECK(approx(ft.current().width, 150.0f));
  CHECK(approx(ft.current().height, 80.0f));

  // Retarget mid-flight back to b0 -> begins smoothly from current (20, 30, 150, 80).
  CHECK(ft.set_target(b0, cfg, 1100.0));
  CHECK(ft.step(1200.0));
  CHECK(approx(ft.current().x, 10.0f));
  CHECK(approx(ft.current().width, 125.0f));

  CHECK(ft.step(1300.0));
  CHECK_FALSE(ft.is_running());
  CHECK(ft.current() == b0);
}

TEST_CASE("animateLayout prop emits MountSetLayoutAnimation for bool, number, and object forms") {
  constexpr const char* kJs = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const mode = signal(0);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 200 });

  const box = element("view");
  bindProp(box, "animateLayout", () => {
    if (mode() === 0) return true;
    if (mode() === 1) return { duration: 240, easing: "ease-in-out" };
    return false;
  });
  prop(box, "onPress", () => mode.update((m) => m + 1));
  append(root, box);
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{320.0f, 200.0f});
  auto init = engine.load_module(kJs, "animate_layout.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId box_id = kInvalidNodeId;
  std::optional<LayoutAnimationConfig> la0;
  for (const auto& item : init.batch.items) {
    if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) box_id = em->id;
    } else if (const auto* la = std::get_if<MountSetLayoutAnimation>(&item)) {
      la0 = la->config;
    }
  }
  REQUIRE(box_id != kInvalidNodeId);
  REQUIRE(la0.has_value());
  CHECK(approx(la0->duration_ms, 180.0f));
  CHECK(la0->easing == EasingKind::EaseOut);

  auto t1 = engine.dispatch_press(box_id);
  std::optional<LayoutAnimationConfig> la1;
  for (const auto& item : t1.batch.items) {
    if (const auto* la = std::get_if<MountSetLayoutAnimation>(&item)) {
      if (la->id == box_id) la1 = la->config;
    }
  }
  REQUIRE(la1.has_value());
  CHECK(approx(la1->duration_ms, 240.0f));
  CHECK(la1->easing == EasingKind::EaseInOut);

  auto t2 = engine.dispatch_press(box_id);
  std::optional<LayoutAnimationConfig> la2;
  for (const auto& item : t2.batch.items) {
    if (const auto* la = std::get_if<MountSetLayoutAnimation>(&item)) {
      if (la->id == box_id) la2 = la->config;
    }
  }
  REQUIRE(la2.has_value());
  CHECK_FALSE(la2->active());
}

TEST_CASE("List stickyHeaderIndices pins section headers and applies push-up collision") {
  // 20 rows, each 40px tall (total 800px).
  // Sticky headers at indices 0 (y=0) and 8 (y=320).
  constexpr const char* kJs = R"js(
import { mount, List } from "cppsh";
import { element, prop, insert, append } from "cppsh:rt";

const rows = [];
for (let i = 0; i < 20; i++) {
  rows.push({
    id: `r-${i}`,
    label: i === 0 ? "HDR-A" : i === 8 ? "HDR-B" : `row-${i}`,
  });
}

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 240 });

  const list = List({
    data: rows,
    estimatedItemHeight: 40,
    estimatedViewportHeight: 240,
    stickyHeaderIndices: [0, 8],
    overscan: 2,
    style: { width: 320, height: 240 },
    renderItem: (item) => {
      const row = element("view");
      prop(row, "style", { height: 40 });
      const t = element("text");
      insert(t, () => item().label);
      append(row, t);
      return row;
    },
  });
  append(root, list);
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{320.0f, 240.0f});
  auto init = engine.load_module(kJs, "sticky_list.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  StickyTracker tr;
  tr.apply(init.batch);

  NodeId scroll_id = kInvalidNodeId;
  NodeId spacer_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::Scroll) scroll_id = cv->id;
    } else if (const auto* ins = std::get_if<MountInsertView>(&item)) {
      if (ins->parent == scroll_id && spacer_id == kInvalidNodeId) spacer_id = ins->child;
    }
  }
  REQUIRE(scroll_id != kInvalidNodeId);
  REQUIRE(spacer_id != kInvalidNodeId);

  // At scroll_y = 0, HDR-A sits naturally at y=0 (no duplicate sticky overlay).
  auto ys0 = tr.slot_ys_for_text("HDR-A", spacer_id);
  REQUIRE(ys0.size() == 1);
  CHECK(approx(ys0[0], 0.0f));

  // Scroll to y = 120 -> HDR-A pins at y = 120!
  auto s1 = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, 120.0f, 320.0f, 240.0f});
  REQUIRE(s1.js.ok);
  tr.apply(s1.batch);
  auto ys1 = tr.slot_ys_for_text("HDR-A", spacer_id);
  bool found_120 = false;
  for (float y : ys1) {
    if (approx(y, 120.0f)) found_120 = true;
  }
  CHECK(found_120);

  // Scroll to y = 300 (20px before HDR-B at y = 320, header_h = 40) -> push-up puts HDR-A at y = 280!
  auto s2 = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, 300.0f, 320.0f, 240.0f});
  REQUIRE(s2.js.ok);
  tr.apply(s2.batch);
  auto ys2 = tr.slot_ys_for_text("HDR-A", spacer_id);
  bool found_280 = false;
  for (float y : ys2) {
    if (approx(y, 280.0f)) found_280 = true;
  }
  CHECK(found_280);

  // Scroll to y = 400 -> sticky switches to HDR-B pinned at y = 400!
  auto s3 = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, 400.0f, 320.0f, 240.0f});
  REQUIRE(s3.js.ok);
  tr.apply(s3.batch);
  auto ys3 = tr.slot_ys_for_text("HDR-B", spacer_id);
  bool found_400 = false;
  for (float y : ys3) {
    if (approx(y, 400.0f)) found_400 = true;
  }
  CHECK(found_400);

  // Scroll back to y = 0 -> sticky overlay cleanly unmounts.
  auto s4 = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, 0.0f, 320.0f, 240.0f});
  REQUIRE(s4.js.ok);
  tr.apply(s4.batch);
  auto ys4 = tr.slot_ys_for_text("HDR-A", spacer_id);
  REQUIRE(ys4.size() == 1);
  CHECK(approx(ys4[0], 0.0f));
}
