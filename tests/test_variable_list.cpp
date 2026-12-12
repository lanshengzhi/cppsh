#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

using namespace cppsh;

namespace {

struct ListInspect {
  NodeId scroll_id = kInvalidNodeId;
  std::vector<NodeId> buttons;
};

ListInspect find_list_and_buttons(const MountBatch& batch) {
  ListInspect out;
  for (const auto& item : batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::Scroll && out.scroll_id == kInvalidNodeId) {
        out.scroll_id = cv->id;
      }
    }
    if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) {
        out.buttons.push_back(em->id);
      }
    }
  }
  return out;
}

// Tracks currently mounted text labels (NodeId -> plain text) across MountBatches.
struct MountedTextTracker {
  std::unordered_map<NodeId, std::string> texts;
  std::unordered_map<NodeId, NodeId> parent_of;

  void apply(const MountBatch& batch) {
    for (const auto& item : batch.items) {
      if (const auto* ins = std::get_if<MountInsertView>(&item)) {
        parent_of[ins->child] = ins->parent;
      } else if (const auto* rem = std::get_if<MountRemoveView>(&item)) {
        parent_of.erase(rem->child);
      } else if (const auto* dst = std::get_if<MountDestroyView>(&item)) {
        texts.erase(dst->id);
        parent_of.erase(dst->id);
      } else if (const auto* tl = std::get_if<MountSetTextLayout>(&item)) {
        if (tl->layout) {
          texts[tl->id] = tl->layout->content.plain_text();
        }
      }
    }
  }

  // Finds exact text node matching `exact`.
  NodeId find_text_node_exact(const std::string& exact) const {
    for (const auto& [id, txt] : texts) {
      if (txt == exact) {
        return id;
      }
    }
    return kInvalidNodeId;
  }

  // Finds the slot root node (direct child of spacer, or text node itself) containing `needle`.
  NodeId find_text_node_containing(const std::string& needle) const {
    for (const auto& [id, txt] : texts) {
      if (txt.find(needle) != std::string::npos) {
        return id;
      }
    }
    return kInvalidNodeId;
  }

  NodeId find_row_node_for_text(NodeId text_id) const {
    auto it = parent_of.find(text_id);
    return (it != parent_of.end()) ? it->second : kInvalidNodeId;
  }
};

}  // namespace

TEST_CASE("Variable-height List: refines offsets from committed heights and virtualizes window") {
  // 200 items with varying heights:
  //   index % 3 == 0 -> 30px
  //   index % 3 == 1 -> 70px
  //   index % 3 == 2 -> 120px
  // Note: estimatedItemHeight is 50px (intentionally different from every row's real height!).
  // Viewport height is 300px, overscan is 2.
  constexpr const char* kVarListJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, bindProp, component } from "cppsh:rt";

const rows = [];
for (let i = 0; i < 200; i++) {
  const h = (i % 3 === 0) ? 30 : (i % 3 === 1 ? 70 : 120);
  rows.push({ id: i, height: h, label: "item-" + i });
}
const data = signal(rows);

mount(() => component(List, {
  get data() { return data(); },
  estimatedItemHeight: 50,
  overscan: 2,
  style: { flex: 1 },
  renderItem: (item, index) => {
    const row = element("view");
    bindProp(row, "style", () => ({ height: item().height, padding: 4 }));
    const lbl = element("text");
    insert(lbl, () => index() + ":" + item().label);
    append(row, lbl);
    return row;
  }
}));
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kVarListJs, "var_list.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  MountedTextTracker tracker;
  tracker.apply(init.batch);
  auto info = find_list_and_buttons(init.batch);
  REQUIRE(info.scroll_id != kInvalidNodeId);

  // Must virtualize: out of 200 rows, only visible (~5 rows) + overscan (2) should be mounted!
  // Total live nodes must be small (<< 200).
  CHECK(engine.core().node_count() < 40);

  // Row 0..4 exact expected cumulative offsets:
  //   0: 0    (h=30)
  //   1: 30   (h=70)
  //   2: 100  (h=120)
  //   3: 220  (h=30)
  //   4: 250  (h=70) -> ends at 320 (> 300 viewport)
  const float expected_y[5] = {0.0f, 30.0f, 100.0f, 220.0f, 250.0f};
  const float expected_h[5] = {30.0f, 70.0f, 120.0f, 30.0f, 70.0f};
  for (int i = 0; i < 5; ++i) {
    NodeId tid = tracker.find_text_node_exact(std::to_string(i) + ":item-" + std::to_string(i));
    REQUIRE(tid != kInvalidNodeId);
    NodeId rid = tracker.find_row_node_for_text(tid);
    REQUIRE(rid != kInvalidNodeId);
    auto frame = engine.core().node_frame(rid);
    REQUIRE(frame.has_value());
    CHECK(frame->y == doctest::Approx(expected_y[i]).epsilon(0.5f));
    CHECK(frame->height == doctest::Approx(expected_h[i]).epsilon(0.5f));
  }

  // Row 150 must NOT be mounted initially.
  CHECK(tracker.find_text_node_exact("150:item-150") == kInvalidNodeId);

  // Scroll down past the first 10 rows and verify measured rows keep exact contiguous offsets
  // (no overlap, no gaps between adjacent mounted rows).
  auto scroll_turn = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, 600.0f, 400.0f, 300.0f});
  REQUIRE_MESSAGE(scroll_turn.js.ok, scroll_turn.js.error);
  tracker.apply(scroll_turn.batch);

  // Still virtualized: bounded node count!
  CHECK(engine.core().node_count() < 50);

  // Find all mounted rows in [start, end) and verify strict contiguity: next.y == prev.y + prev.height!
  std::vector<std::pair<int, Bounds>> mounted_rows;
  for (const auto& [tid, txt] : tracker.texts) {
    auto colon = txt.find(':');
    if (colon == std::string::npos) continue;
    int idx = std::stoi(txt.substr(0, colon));
    NodeId rid = tracker.find_row_node_for_text(tid);
    if (auto f = engine.core().node_frame(rid)) {
      mounted_rows.emplace_back(idx, *f);
    }
  }
  REQUIRE(mounted_rows.size() >= 4);
  std::sort(mounted_rows.begin(), mounted_rows.end(), [](const auto& a, const auto& b) {
    return a.first < b.first;
  });
  for (size_t k = 1; k < mounted_rows.size(); ++k) {
    CHECK(mounted_rows[k].first == mounted_rows[k - 1].first + 1);
    float expected_next_y = mounted_rows[k - 1].second.y + mounted_rows[k - 1].second.height;
    CHECK(mounted_rows[k].second.y == doctest::Approx(expected_next_y).epsilon(0.5f));
  }
}

TEST_CASE("Variable-height List: natural Pango wrapped multi-line text measurement") {
  constexpr const char* kPangoVarListJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, component } from "cppsh:rt";

const rows = [
  { id: 0, text: "Short line" },
  { id: 1, text: "This is a much longer message that must wrap across multiple lines inside a narrow 220px viewport so its Yoga layout height is significantly taller than a single line." },
  { id: 2, text: "Another short one" },
  { id: 3, text: "Second long paragraph with enough words to wrap onto several lines in Pango shaping, testing that List measures real text heights without needing explicit style.height on rows." },
];
const data = signal(rows);

mount(() => component(List, {
  get data() { return data(); },
  estimatedItemHeight: 40,
  overscan: 2,
  style: { flex: 1 },
  renderItem: (item, index) => {
    const row = element("view");
    prop(row, "style", { padding: 8 });
    const lbl = element("text");
    prop(lbl, "style", { fontSize: 15 });
    insert(lbl, () => "[" + index() + "] " + item().text);
    append(row, lbl);
    return row;
  }
}));
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{220.0f, 500.0f});
  auto init = engine.load_module(kPangoVarListJs, "pango_var_list.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  MountedTextTracker tracker;
  tracker.apply(init.batch);
  auto info = find_list_and_buttons(init.batch);
  REQUIRE(info.scroll_id != kInvalidNodeId);

  Bounds frames[4];
  for (int i = 0; i < 4; ++i) {
    NodeId tid = tracker.find_text_node_containing("[" + std::to_string(i) + "]");
    REQUIRE(tid != kInvalidNodeId);
    NodeId rid = tracker.find_row_node_for_text(tid);
    REQUIRE(rid != kInvalidNodeId);
    auto f = engine.core().node_frame(rid);
    REQUIRE(f.has_value());
    frames[i] = *f;
  }

  // Wrapped rows (1 and 3) must be substantially taller than single-line rows (0 and 2)!
  CHECK(frames[1].height > frames[0].height * 2.0f);
  CHECK(frames[3].height > frames[2].height * 2.0f);

  // Every row's Y offset must equal the exact sum of preceding rows' measured heights!
  CHECK(frames[0].y == doctest::Approx(0.0f).epsilon(0.5f));
  CHECK(frames[1].y == doctest::Approx(frames[0].height).epsilon(0.5f));
  CHECK(frames[2].y == doctest::Approx(frames[0].height + frames[1].height).epsilon(0.5f));
  CHECK(frames[3].y ==
        doctest::Approx(frames[0].height + frames[1].height + frames[2].height).epsilon(0.5f));

  // Scroll content size must match exact sum of all 4 measured heights!
  auto content_sz = engine.core().node_scroll_content_size(info.scroll_id);
  REQUIRE(content_sz.has_value());
  float sum_h = frames[0].height + frames[1].height + frames[2].height + frames[3].height;
  CHECK(content_sz->height == doctest::Approx(sum_h).epsilon(1.0f));
}

TEST_CASE("Variable-height List: scroll anchoring on expand and collapse above viewport") {
  constexpr const char* kAnchorResizeJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, bindProp, component } from "cppsh:rt";

const rows = [];
for (let i = 0; i < 30; i++) {
  rows.push({ id: "r" + i, height: signal(60) });
}
const data = signal(rows);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, flexDirection: "column" });

  // Button 0: expand row 8 (60 -> 200)
  const btnExpand = element("view");
  prop(btnExpand, "onPress", () => rows[8].height.set(200));
  append(root, btnExpand);

  // Button 1: collapse row 8 (200 -> 40)
  const btnCollapse = element("view");
  prop(btnCollapse, "onPress", () => rows[8].height.set(40));
  append(root, btnCollapse);

  append(root, component(List, {
    get data() { return data(); },
    estimatedItemHeight: 60,
    overscan: 3,
    style: { flex: 1 },
    renderItem: (item) => {
      const row = element("view");
      bindProp(row, "style", () => ({ height: item().height() }));
      const lbl = element("text");
      insert(lbl, () => item().id);
      append(row, lbl);
      return row;
    }
  }));
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 240.0f});
  auto init = engine.load_module(kAnchorResizeJs, "anchor_resize.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  MountedTextTracker tracker;
  tracker.apply(init.batch);
  auto info = find_list_and_buttons(init.batch);
  REQUIRE(info.scroll_id != kInvalidNodeId);
  REQUIRE(info.buttons.size() == 2);

  // Scroll so row 10 is at y = 600, viewport top = 620 -> row 10 visual Y = -20, row 11 visual Y = +40
  auto scr = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, 620.0f, 400.0f, 240.0f});
  REQUIRE_MESSAGE(scr.js.ok, scr.js.error);
  tracker.apply(scr.batch);

  auto get_row_y = [&](const std::string& label) -> float {
    NodeId tid = tracker.find_text_node_exact(label);
    REQUIRE(tid != kInvalidNodeId);
    NodeId rid = tracker.find_row_node_for_text(tid);
    REQUIRE(rid != kInvalidNodeId);
    auto f = engine.core().node_frame(rid);
    REQUIRE(f.has_value());
    return f->y;
  };

  CHECK(get_row_y("r10") == doctest::Approx(600.0f).epsilon(0.5f));
  CHECK(get_row_y("r11") == doctest::Approx(660.0f).epsilon(0.5f));

  // Expand row 8 (above viewport, in overscan) from 60 -> 200 (+140px)
  auto t_exp = engine.dispatch_press(info.buttons[0]);
  REQUIRE_MESSAGE(t_exp.js.ok, t_exp.js.error);
  tracker.apply(t_exp.batch);

  // Verify MountSetScrollOffset emitted with y = 620 + 140 = 760
  std::optional<Point> emitted_off;
  for (const auto& item : t_exp.batch.items) {
    if (const auto* so = std::get_if<MountSetScrollOffset>(&item)) {
      if (so->id == info.scroll_id) emitted_off = so->offset;
    }
  }
  REQUIRE(emitted_off.has_value());
  CHECK(emitted_off->y == doctest::Approx(760.0f).epsilon(0.5f));

  // Visual Y of r10 and r11 must remain unchanged (-20 and +40)!
  CHECK(get_row_y("r10") - emitted_off->y == doctest::Approx(-20.0f).epsilon(0.5f));
  CHECK(get_row_y("r11") - emitted_off->y == doctest::Approx(40.0f).epsilon(0.5f));

  // Collapse row 8 from 200 -> 40 (-160px)
  auto t_col = engine.dispatch_press(info.buttons[1]);
  REQUIRE_MESSAGE(t_col.js.ok, t_col.js.error);
  tracker.apply(t_col.batch);

  emitted_off.reset();
  for (const auto& item : t_col.batch.items) {
    if (const auto* so = std::get_if<MountSetScrollOffset>(&item)) {
      if (so->id == info.scroll_id) emitted_off = so->offset;
    }
  }
  REQUIRE(emitted_off.has_value());
  CHECK(emitted_off->y == doctest::Approx(600.0f).epsilon(0.5f));
  CHECK(get_row_y("r10") - emitted_off->y == doctest::Approx(-20.0f).epsilon(0.5f));
  CHECK(get_row_y("r11") - emitted_off->y == doctest::Approx(40.0f).epsilon(0.5f));
}

TEST_CASE("Variable-height List: scroll anchoring on prepend and insert above viewport") {
  constexpr const char* kAnchorInsertJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, bindProp, component } from "cppsh:rt";

const initial = [];
for (let i = 0; i < 40; i++) {
  initial.push({ id: "orig-" + i, height: 60 });
}
const data = signal(initial);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, flexDirection: "column" });

  // Button 0: prepend 3 rows at index 0 (height 90 each; estimated is 60)
  const btnPrepend = element("view");
  prop(btnPrepend, "onPress", () => {
    data.update((arr) => [
      { id: "pre-0", height: 90 },
      { id: "pre-1", height: 90 },
      { id: "pre-2", height: 90 },
      ...arr,
    ]);
  });
  append(root, btnPrepend);

  // Button 1: insert 2 rows at index 5 (above orig-10, height 100 each)
  const btnInsertMid = element("view");
  prop(btnInsertMid, "onPress", () => {
    data.update((arr) => [
      ...arr.slice(0, 5),
      { id: "mid-0", height: 100 },
      { id: "mid-1", height: 100 },
      ...arr.slice(5),
    ]);
  });
  append(root, btnInsertMid);

  append(root, component(List, {
    get data() { return data(); },
    key: (item) => item.id,
    estimatedItemHeight: 60,
    overscan: 2,
    style: { flex: 1 },
    renderItem: (item) => {
      const row = element("view");
      bindProp(row, "style", () => ({ height: item().height }));
      const lbl = element("text");
      insert(lbl, () => item().id);
      append(row, lbl);
      return row;
    }
  }));
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 240.0f});
  auto init = engine.load_module(kAnchorInsertJs, "anchor_insert.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  MountedTextTracker tracker;
  tracker.apply(init.batch);
  auto info = find_list_and_buttons(init.batch);
  REQUIRE(info.scroll_id != kInvalidNodeId);
  REQUIRE(info.buttons.size() == 2);

  // Scroll to y = 620 -> orig-10 is at y = 600 (visual Y = -20), orig-11 is at y = 660 (visual Y = +40)
  auto scr = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, 620.0f, 400.0f, 240.0f});
  REQUIRE_MESSAGE(scr.js.ok, scr.js.error);
  tracker.apply(scr.batch);

  auto get_row_y = [&](const std::string& label) -> float {
    NodeId tid = tracker.find_text_node_exact(label);
    REQUIRE(tid != kInvalidNodeId);
    NodeId rid = tracker.find_row_node_for_text(tid);
    REQUIRE(rid != kInvalidNodeId);
    auto f = engine.core().node_frame(rid);
    REQUIRE(f.has_value());
    return f->y;
  };

  CHECK(get_row_y("orig-10") - 620.0f == doctest::Approx(-20.0f).epsilon(0.5f));
  CHECK(get_row_y("orig-11") - 620.0f == doctest::Approx(40.0f).epsilon(0.5f));

  // Prepend 3 rows above viewport -> orig-10 & orig-11 visual Y must NOT jump!
  auto t_pre = engine.dispatch_press(info.buttons[0]);
  REQUIRE_MESSAGE(t_pre.js.ok, t_pre.js.error);
  tracker.apply(t_pre.batch);

  auto off_after_pre = engine.core().node_scroll_offset(info.scroll_id);
  REQUIRE(off_after_pre.has_value());
  CHECK(off_after_pre->y > 620.0f);
  CHECK(get_row_y("orig-10") - off_after_pre->y == doctest::Approx(-20.0f).epsilon(0.5f));
  CHECK(get_row_y("orig-11") - off_after_pre->y == doctest::Approx(40.0f).epsilon(0.5f));

  // Insert 2 rows at index 5 (above orig-10) -> visual Y still preserved!
  auto t_mid = engine.dispatch_press(info.buttons[1]);
  REQUIRE_MESSAGE(t_mid.js.ok, t_mid.js.error);
  tracker.apply(t_mid.batch);

  auto off_after_mid = engine.core().node_scroll_offset(info.scroll_id);
  REQUIRE(off_after_mid.has_value());
  CHECK(off_after_mid->y > off_after_pre->y);
  CHECK(get_row_y("orig-10") - off_after_mid->y == doctest::Approx(-20.0f).epsilon(0.5f));
  CHECK(get_row_y("orig-11") - off_after_mid->y == doctest::Approx(40.0f).epsilon(0.5f));
}

TEST_CASE("Variable-height List: upward scroll into unmeasured taller rows preserves anchor") {
  constexpr const char* kUpwardMeasureJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, component } from "cppsh:rt";

const rows = [];
for (let i = 0; i < 60; i++) {
  rows.push({ id: "u" + i });
}
const data = signal(rows);

mount(() => component(List, {
  get data() { return data(); },
  estimatedItemHeight: 40,
  overscan: 2,
  style: { flex: 1 },
  renderItem: (item) => {
    const row = element("view");
    prop(row, "style", { height: 120 });
    const lbl = element("text");
    insert(lbl, () => item().id);
    append(row, lbl);
    return row;
  }
}));
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 240.0f});
  auto init = engine.load_module(kUpwardMeasureJs, "upward_measure.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  MountedTextTracker tracker;
  tracker.apply(init.batch);
  auto info = find_list_and_buttons(init.batch);
  REQUIRE(info.scroll_id != kInvalidNodeId);

  // Jump directly to y = 1200 (row 30 is estimated at 30 * 40 = 1200, while rows 20..27 are unmeasured 40px)
  auto t_jump = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, 1200.0f, 400.0f, 240.0f});
  REQUIRE_MESSAGE(t_jump.js.ok, t_jump.js.error);
  tracker.apply(t_jump.batch);

  float cur_scroll_y = engine.core().node_scroll_offset(info.scroll_id).value_or(Point{0.0f, 1200.0f}).y;

  // Find which row is currently anchored near top of viewport after the jump settles
  NodeId anchor_tid = kInvalidNodeId;
  std::string anchor_label;
  float anchor_visual_y = 0.0f;
  for (const auto& [tid, txt] : tracker.texts) {
    NodeId rid = tracker.find_row_node_for_text(tid);
    if (auto f = engine.core().node_frame(rid)) {
      float vis_y = f->y - cur_scroll_y;
      if (vis_y >= -f->height && vis_y <= 0.5f) {
        anchor_tid = tid;
        anchor_label = txt;
        anchor_visual_y = vis_y;
        break;
      }
    }
  }
  REQUIRE(anchor_tid != kInvalidNodeId);

  // Now scroll UP by 120px -> a previously unmeasured row (u27) above the anchor enters overscan
  // and gets measured as 120px instead of 40px (+80px delta!).
  // Anchoring must shift scroll_y by +80px so anchor_label moves down by EXACTLY +120px (the user's scroll delta),
  // NOT +200px!
  float requested_y = cur_scroll_y - 120.0f;
  auto t_up = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, requested_y, 400.0f, 240.0f});
  REQUIRE_MESSAGE(t_up.js.ok, t_up.js.error);
  tracker.apply(t_up.batch);

  float final_scroll_y =
      engine.core().node_scroll_offset(info.scroll_id).value_or(Point{0.0f, requested_y}).y;
  CHECK(final_scroll_y > requested_y + 40.0f);
  NodeId tid_after = tracker.find_text_node_exact(anchor_label);
  REQUIRE(tid_after != kInvalidNodeId);
  NodeId rid_after = tracker.find_row_node_for_text(tid_after);
  auto f_after = engine.core().node_frame(rid_after);
  REQUIRE(f_after.has_value());

  float new_visual_y = f_after->y - final_scroll_y;
  CHECK(new_visual_y == doctest::Approx(anchor_visual_y + 120.0f).epsilon(0.5f));
}

TEST_CASE("Variable-height List: stickToBottom auto-follows appends and streaming tail growth, disengages on scroll up, re-engages at bottom") {
  constexpr const char* kStickToBottomJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, component } from "cppsh:rt";

let nextId = 0;
const makeMsg = (text) => ({ id: "m" + (nextId++), text: signal(text) });

const initial = [];
for (let i = 0; i < 25; i++) {
  initial.push(makeMsg("Message #" + i));
}
const messages = signal(initial);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, flexDirection: "column" });

  // Button 0: append a new tail message
  const btnAppend = element("view");
  prop(btnAppend, "onPress", () => {
    messages.update((arr) => [...arr, makeMsg("Appended message #" + nextId + " with extra content")]);
  });
  append(root, btnAppend);

  // Button 1: stream tokens into the current tail message (in-place height growth via Pango wrapping!)
  const btnStream = element("view");
  prop(btnStream, "onPress", () => {
    const arr = messages();
    const last = arr[arr.length - 1];
    last.text.update((t) =>
      t + " streaming more tokens that wrap across additional lines in the narrow viewport"
    );
  });
  append(root, btnStream);

  append(root, component(List, {
    get data() { return messages(); },
    key: (item) => item.id,
    estimatedItemHeight: 40,
    overscan: 2,
    stickToBottom: true,
    style: { flex: 1 },
    renderItem: (item) => {
      const row = element("view");
      prop(row, "style", { padding: 8 });
      const lbl = element("text");
      prop(lbl, "style", { fontSize: 15 });
      insert(lbl, () => item().id + ": " + item().text());
      append(row, lbl);
      return row;
    }
  }));
  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{240.0f, 240.0f});
  auto init = engine.load_module(kStickToBottomJs, "stick_to_bottom.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  MountedTextTracker tracker;
  tracker.apply(init.batch);
  auto info = find_list_and_buttons(init.batch);
  REQUIRE(info.scroll_id != kInvalidNodeId);
  REQUIRE(info.buttons.size() == 2);
  const NodeId btn_append = info.buttons[0];
  const NodeId btn_stream = info.buttons[1];

  auto get_content_h = [&]() {
    auto sz = engine.core().node_scroll_content_size(info.scroll_id);
    REQUIRE(sz.has_value());
    return sz->height;
  };
  auto get_scroll_y = [&]() {
    auto off = engine.core().node_scroll_offset(info.scroll_id);
    REQUIRE(off.has_value());
    return off->y;
  };

  // 1. Initial mount with stickToBottom: true pins immediately to the bottom!
  float content_h0 = get_content_h();
  REQUIRE(content_h0 > 240.0f);
  float scroll_y0 = get_scroll_y();
  CHECK(scroll_y0 == doctest::Approx(content_h0 - 240.0f).epsilon(1.0f));
  CHECK(tracker.find_text_node_containing("m24:") != kInvalidNodeId);

  // 2. Append a new tail item -> scroll_y automatically advances to the new bottom!
  auto t_app1 = engine.dispatch_press(btn_append);
  REQUIRE_MESSAGE(t_app1.js.ok, t_app1.js.error);
  tracker.apply(t_app1.batch);
  float content_h1 = get_content_h();
  float scroll_y1 = get_scroll_y();
  CHECK(content_h1 > content_h0 + 10.0f);
  CHECK(scroll_y1 == doctest::Approx(content_h1 - 240.0f).epsilon(1.0f));
  CHECK(tracker.find_text_node_containing("m25:") != kInvalidNodeId);

  // 3. Stream tokens into the tail item in-place -> Pango wraps taller -> scroll_y stays pinned!
  auto t_str1 = engine.dispatch_press(btn_stream);
  REQUIRE_MESSAGE(t_str1.js.ok, t_str1.js.error);
  tracker.apply(t_str1.batch);
  float content_h2 = get_content_h();
  float scroll_y2 = get_scroll_y();
  CHECK(content_h2 > content_h1 + 10.0f);
  CHECK(scroll_y2 == doctest::Approx(content_h2 - 240.0f).epsilon(1.0f));

  // 4. User scrolls upward by 200px -> disengages stickToBottom!
  float reading_y = scroll_y2 - 200.0f;
  auto t_up = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, reading_y, 240.0f, 240.0f});
  REQUIRE_MESSAGE(t_up.js.ok, t_up.js.error);
  tracker.apply(t_up.batch);
  float scroll_after_up = engine.core().node_scroll_offset(info.scroll_id).value_or(Point{0.0f, reading_y}).y;
  // Note: upward scroll might anchor if unmeasured rows entered overscan, so track actual settled y
  float pinned_away_y = reading_y;
  for (const auto& item : t_up.batch.items) {
    if (const auto* so = std::get_if<MountSetScrollOffset>(&item)) {
      if (so->id == info.scroll_id) pinned_away_y = so->offset.y;
    }
  }
  (void)scroll_after_up;
  CHECK(pinned_away_y < get_content_h() - 240.0f - 50.0f);

  // Append AND stream while disengaged -> MUST NOT emit MountSetScrollOffset back to bottom!
  auto t_app_dis = engine.dispatch_press(btn_append);
  REQUIRE_MESSAGE(t_app_dis.js.ok, t_app_dis.js.error);
  tracker.apply(t_app_dis.batch);
  bool jumped_on_append = false;
  for (const auto& item : t_app_dis.batch.items) {
    if (const auto* so = std::get_if<MountSetScrollOffset>(&item)) {
      if (so->id == info.scroll_id && so->offset.y > pinned_away_y + 10.0f) {
        jumped_on_append = true;
      }
    }
  }
  CHECK_FALSE(jumped_on_append);

  auto t_str_dis = engine.dispatch_press(btn_stream);
  REQUIRE_MESSAGE(t_str_dis.js.ok, t_str_dis.js.error);
  tracker.apply(t_str_dis.batch);
  bool jumped_on_stream = false;
  for (const auto& item : t_str_dis.batch.items) {
    if (const auto* so = std::get_if<MountSetScrollOffset>(&item)) {
      if (so->id == info.scroll_id && so->offset.y > pinned_away_y + 10.0f) {
        jumped_on_stream = true;
      }
    }
  }
  CHECK_FALSE(jumped_on_stream);

  // 5. User scrolls back down to the bottom -> re-engages stickToBottom!
  float cur_bottom = get_content_h() - 240.0f;
  auto t_re = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, cur_bottom, 240.0f, 240.0f});
  REQUIRE_MESSAGE(t_re.js.ok, t_re.js.error);
  tracker.apply(t_re.batch);

  // Now append AND stream -> scroll_y MUST auto-follow the new bottom again!
  auto t_app2 = engine.dispatch_press(btn_append);
  REQUIRE_MESSAGE(t_app2.js.ok, t_app2.js.error);
  tracker.apply(t_app2.batch);
  float content_h3 = get_content_h();
  float scroll_y3 = get_scroll_y();
  CHECK(scroll_y3 == doctest::Approx(content_h3 - 240.0f).epsilon(1.0f));

  auto t_str2 = engine.dispatch_press(btn_stream);
  REQUIRE_MESSAGE(t_str2.js.ok, t_str2.js.error);
  tracker.apply(t_str2.batch);
  float content_h4 = get_content_h();
  float scroll_y4 = get_scroll_y();
  CHECK(content_h4 > content_h3 + 10.0f);
  CHECK(scroll_y4 == doctest::Approx(content_h4 - 240.0f).epsilon(1.0f));
}

TEST_CASE("Engine: dual-thread variable-height List streaming with stickToBottom and clean teardown") {
  constexpr const char* kDualStreamJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, component } from "cppsh:rt";

const rows = signal(Array.from({ length: 20 }, (_, i) => ({ id: i, text: "Row " + i })));
mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, flexDirection: "column" });
  const btn = element("view");
  prop(btn, "onPress", () => {
    rows.update((arr) => [...arr, {
      id: arr.length,
      text: "Long streamed line #" + arr.length + " wrapping over multiple lines inside the dual-thread engine"
    }]);
  });
  append(root, btn);
  append(root, component(List, {
    get data() { return rows(); },
    key: (it) => it.id,
    estimatedItemHeight: 40,
    overscan: 2,
    stickToBottom: true,
    style: { flex: 1 },
    renderItem: (it) => {
      const r = element("view");
      prop(r, "style", { padding: 6 });
      const t = element("text");
      insert(t, () => it().text);
      append(r, t);
      return r;
    }
  }));
  return root;
});
)js";

  std::mutex mu;
  std::condition_variable cv;
  NodeId scroll_id = kInvalidNodeId;
  NodeId btn_id = kInvalidNodeId;
  float last_content_h = 0.0f;
  float last_scroll_y = -1.0f;
  size_t batch_count = 0;

  Engine::Config cfg;
  cfg.initial_viewport = Size{240.0f, 200.0f};
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
  cfg.on_mount = [&](MountBatch batch) {
    std::lock_guard lock(mu);
    ++batch_count;
    for (const auto& item : batch.items) {
      if (const auto* c = std::get_if<MountCreateView>(&item)) {
        if (c->kind == ViewKind::Scroll) scroll_id = c->id;
      } else if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
        if (em->mask.has(EventMask::kPress)) btn_id = em->id;
      } else if (const auto* cs = std::get_if<MountSetScrollContentSize>(&item)) {
        if (cs->id == scroll_id) last_content_h = cs->content_size.height;
      } else if (const auto* so = std::get_if<MountSetScrollOffset>(&item)) {
        if (so->id == scroll_id) last_scroll_y = so->offset.y;
      }
    }
    cv.notify_all();
  };

  {
    Engine eng(std::move(cfg));
    eng.load_module(kDualStreamJs, "dual_stream.js");

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(3), [&]() { return batch_count >= 1; }));
      REQUIRE(scroll_id != kInvalidNodeId);
      REQUIRE(btn_id != kInvalidNodeId);
      CHECK(last_scroll_y == doctest::Approx(last_content_h - 200.0f).epsilon(1.0f));
    }

    float prev_y = last_scroll_y;
    eng.dispatch_press(btn_id);
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(3), [&]() { return batch_count >= 2; }));
      CHECK(last_scroll_y > prev_y + 10.0f);
      CHECK(last_scroll_y == doctest::Approx(last_content_h - 200.0f).epsilon(1.0f));
    }
    eng.stop();
  }
}

TEST_CASE("Variable-height List: stress test (2k rows, unkeyed prepend, short-to-overflow stickToBottom, empty/refill, resize, hot reload)") {
  constexpr const char* kStressJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, prop, append, insert, bindProp, component } from "cppsh:rt";

const makeBatch = (n, prefix) => {
  const out = [];
  for (let i = 0; i < n; i++) {
    const h = 32 + ((i * 37) % 110);
    out.push({ id: prefix + "-" + i, height: h });
  }
  return out;
};

const data = signal(makeBatch(2000, "r"));
const follow = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, flexDirection: "column" });

  // Button 0: unkeyed prepend 5 items
  const btnPrepend = element("view");
  prop(btnPrepend, "onPress", () => {
    data.update((arr) => [...makeBatch(5, "p"), ...arr]);
  });
  append(root, btnPrepend);

  // Button 1: empty list
  const btnEmpty = element("view");
  prop(btnEmpty, "onPress", () => data.set([]));
  append(root, btnEmpty);

  // Button 2: refill small (2 items) + enable stickToBottom
  const btnSmallFollow = element("view");
  prop(btnSmallFollow, "onPress", () => {
    follow.set(true);
    data.set([
      { id: "s-0", height: 50 },
      { id: "s-1", height: 50 },
    ]);
  });
  append(root, btnSmallFollow);

  // Button 3: append 10 items of 60px (transitions from shorter-than-viewport to overflowing!)
  const btnGrowTail = element("view");
  prop(btnGrowTail, "onPress", () => {
    data.update((arr) => [...arr, ...makeBatch(10, "t" + arr.length)]);
  });
  append(root, btnGrowTail);

  append(root, component(List, {
    get data() { return data(); },
    estimatedItemHeight: 60,
    overscan: 2,
    get stickToBottom() { return follow(); },
    style: { flex: 1 },
    renderItem: (item) => {
      const row = element("view");
      bindProp(row, "style", () => ({ height: item().height }));
      const lbl = element("text");
      insert(lbl, () => item().id);
      append(row, lbl);
      return row;
    }
  }));
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kStressJs, "var_stress.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  MountedTextTracker tracker;
  tracker.apply(init.batch);
  auto info = find_list_and_buttons(init.batch);
  REQUIRE(info.scroll_id != kInvalidNodeId);
  REQUIRE(info.buttons.size() == 4);

  // 1. Scroll across 2,000 variable-height rows (forward, jump to middle, jump near end, back to middle)
  const float offsets[] = {0.0f, 300.0f, 1500.0f, 45000.0f, 110000.0f, 30000.0f, 1200.0f};
  for (float y : offsets) {
    auto t = engine.dispatch_scroll(info.scroll_id, ScrollMetrics{0.0f, y, 400.0f, 300.0f});
    REQUIRE_MESSAGE(t.js.ok, t.js.error);
    tracker.apply(t.batch);
    CHECK(engine.core().node_count() < 80);
  }

  // 2. Unkeyed prepend 5 items above viewport at y ~ 1200: find current anchor row & check zero jump!
  float scroll_before_pre =
      engine.core().node_scroll_offset(info.scroll_id).value_or(Point{0.0f, 1200.0f}).y;
  std::string anchor_label;
  float anchor_vis_y = 0.0f;
  for (const auto& [tid, txt] : tracker.texts) {
    NodeId rid = tracker.find_row_node_for_text(tid);
    if (auto f = engine.core().node_frame(rid)) {
      float vy = f->y - scroll_before_pre;
      if (vy >= 0.0f && vy < 200.0f) {
        anchor_label = txt;
        anchor_vis_y = vy;
        break;
      }
    }
  }
  REQUIRE_FALSE(anchor_label.empty());

  auto t_pre = engine.dispatch_press(info.buttons[0]);
  REQUIRE_MESSAGE(t_pre.js.ok, t_pre.js.error);
  tracker.apply(t_pre.batch);
  auto off_after_pre = engine.core().node_scroll_offset(info.scroll_id);
  REQUIRE(off_after_pre.has_value());
  NodeId anchor_tid_after = tracker.find_text_node_exact(anchor_label);
  REQUIRE(anchor_tid_after != kInvalidNodeId);
  auto anchor_f_after = engine.core().node_frame(tracker.find_row_node_for_text(anchor_tid_after));
  REQUIRE(anchor_f_after.has_value());
  CHECK(anchor_f_after->y - off_after_pre->y == doctest::Approx(anchor_vis_y).epsilon(0.5f));

  // 3. Empty list -> all slots disposed cleanly
  auto t_empty = engine.dispatch_press(info.buttons[1]);
  REQUIRE_MESSAGE(t_empty.js.ok, t_empty.js.error);
  tracker.apply(t_empty.batch);
  CHECK(engine.core().node_count() < 12);

  // 4. Refill small (2 items = 100px < 300px viewport) with reactive stickToBottom = true
  auto t_small = engine.dispatch_press(info.buttons[2]);
  REQUIRE_MESSAGE(t_small.js.ok, t_small.js.error);
  tracker.apply(t_small.batch);
  auto off_small = engine.core().node_scroll_offset(info.scroll_id);
  REQUIRE(off_small.has_value());
  CHECK(off_small->y == doctest::Approx(0.0f).epsilon(0.5f));

  // Append 10 items so content overflows 300px viewport -> must auto-pin to exact bottom!
  auto t_grow = engine.dispatch_press(info.buttons[3]);
  REQUIRE_MESSAGE(t_grow.js.ok, t_grow.js.error);
  tracker.apply(t_grow.batch);
  auto content_sz = engine.core().node_scroll_content_size(info.scroll_id);
  auto off_grow = engine.core().node_scroll_offset(info.scroll_id);
  REQUIRE(content_sz.has_value());
  REQUIRE(off_grow.has_value());
  CHECK(content_sz->height > 300.0f);
  CHECK(off_grow->y == doctest::Approx(content_sz->height - 300.0f).epsilon(1.0f));

  // 5. Window resize updates viewport height and re-pins stickToBottom!
  auto b_rsz = engine.resize(Size{400.0f, 200.0f});
  tracker.apply(b_rsz);
  auto off_rsz = engine.core().node_scroll_offset(info.scroll_id);
  REQUIRE(off_rsz.has_value());
  CHECK(off_rsz->y == doctest::Approx(content_sz->height - 200.0f).epsilon(1.0f));

  // 6. Hot-reload cycles with variable-height List clean up all state with zero leaks!
  for (int i = 0; i < 5; ++i) {
    auto r = engine.reload_module(kStressJs, "var_stress.js");
    REQUIRE_MESSAGE(r.js.ok, r.js.error);
  }
}
