#include "cppsh/core/core.hpp"
#include "cppsh/core/text.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/cppsh_view.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace cppsh;
using cppsh::linux_platform::PangoTextEngine;

TEST_CASE("PreparedText + PangoTextEngine: hit-testing, word boundaries, and selection rects") {
  PangoTextEngine engine;

  SUBCASE("single-line ASCII hit-testing and selection rects") {
    AttributedText text;
    TextSpan span;
    span.text = "Hello world";
    span.style.font_size = 16.0f;
    text.spans.push_back(span);

    Size sz = engine.measure(text, 0.0f);
    REQUIRE(sz.width > 40.0f);
    REQUIRE(sz.height > 10.0f);

    // Non-selectable default skips lines/clusters for hot-path throughput
    auto fast_prepared = engine.layout(text, sz.width, sz.height, /*include_selection_geometry=*/false);
    REQUIRE(fast_prepared != nullptr);
    CHECK(fast_prepared->has_selection_geometry == false);
    CHECK(fast_prepared->lines.empty());
    CHECK(fast_prepared->clusters.empty());
    CHECK(fast_prepared->line_count == 1);

    auto prepared = engine.layout(text, sz.width, sz.height, /*include_selection_geometry=*/true);
    REQUIRE(prepared != nullptr);
    CHECK(prepared->has_selection_geometry == true);
    CHECK(prepared->line_count == 1);
    REQUIRE(prepared->lines.size() == 1);
    REQUIRE(prepared->clusters.size() == 11);

    float mid_y = sz.height * 0.5f;
    // Far left -> offset 0; far right -> full byte length (11)
    CHECK(prepared->hit_test(-5.0f, mid_y) == 0);
    CHECK(prepared->hit_test(0.0f, mid_y) == 0);
    CHECK(prepared->hit_test(sz.width + 20.0f, mid_y) == 11);

    // Hit-testing at the center of each cluster must land monotonically across characters
    uint32_t prev = 0;
    for (const auto& c : prepared->clusters) {
      uint32_t ch_off = prepared->hit_test_char(c.x + c.width * 0.5f, mid_y);
      CHECK(ch_off == c.byte_start);
      // Left quarter snaps to byte_start, right quarter snaps to byte_end
      CHECK(prepared->hit_test(c.x + c.width * 0.15f, mid_y) == c.byte_start);
      CHECK(prepared->hit_test(c.x + c.width * 0.85f, mid_y) == c.byte_end);
      CHECK(c.byte_start >= prev);
      prev = c.byte_end;
    }

    // Word boundaries: "Hello" = [0, 5), " " = [5, 6), "world" = [6, 11)
    CHECK(prepared->word_range(0) == TextRange{0, 5});
    CHECK(prepared->word_range(4) == TextRange{0, 5});
    CHECK(prepared->word_range(5) == TextRange{5, 6});
    CHECK(prepared->word_range(6) == TextRange{6, 11});
    CHECK(prepared->word_range(10) == TextRange{6, 11});
    CHECK(prepared->word_range(11) == TextRange{6, 11});

    // Selection rects for "world" [6, 11)
    auto rects = prepared->selection_rects(6, 11);
    REQUIRE(rects.size() == 1);
    CHECK(rects[0].x > 20.0f);
    CHECK(rects[0].width > 20.0f);
    CHECK(rects[0].height > 10.0f);
    CHECK(rects[0].x + rects[0].width <= sz.width + 2.0f);
    CHECK(prepared->slice_text(6, 11) == "world");
    CHECK(prepared->selection_rects(5, 5).empty());
  }

  SUBCASE("wrapped multi-line inline-styled spans produce accurate per-line selection rects") {
    AttributedText text;
    TextSpan s1;
    s1.text = "Alpha ";
    s1.style.font_size = 16.0f;
    TextSpan s2;
    s2.text = "BetaGamma";
    s2.style.font_size = 20.0f;
    s2.style.font_weight = FontWeight::Bold;
    TextSpan s3;
    s3.text = " Delta Epsilon";
    s3.style.font_size = 16.0f;
    text.spans = {s1, s2, s3};

    // Narrow width forces wrapping across >= 2 lines
    Points wrap_w = 120.0f;
    Size sz = engine.measure(text, wrap_w);
    auto prepared = engine.layout(text, wrap_w, sz.height, /*include_selection_geometry=*/true);
    REQUIRE(prepared != nullptr);
    REQUIRE(prepared->line_count >= 2);
    REQUIRE(prepared->lines.size() == prepared->line_count);

    std::string plain = text.plain_text();
    // Selecting across the entire text produces one rect per line, ordered top-to-bottom
    auto full_rects = prepared->selection_rects(0, static_cast<uint32_t>(plain.size()));
    REQUIRE(full_rects.size() == prepared->line_count);
    for (size_t i = 0; i < full_rects.size(); ++i) {
      CHECK(full_rects[i].width > 0.0f);
      CHECK(full_rects[i].height > 0.0f);
      if (i > 0) {
        CHECK(full_rects[i].y >= full_rects[i - 1].y + full_rects[i - 1].height - 0.5f);
      }
    }

    // Hit-testing on line 0 vs line 1 produces offsets belonging to each line
    const auto& l0 = prepared->lines[0];
    const auto& l1 = prepared->lines[1];
    uint32_t off0 = prepared->hit_test(l0.x + l0.width * 0.5f, l0.y + l0.height * 0.5f);
    uint32_t off1 = prepared->hit_test(l1.x + l1.width * 0.5f, l1.y + l1.height * 0.5f);
    CHECK(off0 <= l0.byte_end);
    CHECK(off1 >= l1.byte_start);
    CHECK(off1 > off0);

    // Partial selection spanning from inside line 0 to inside line 1 produces 2 rects
    auto partial = prepared->selection_rects(2, l1.byte_start + 3);
    REQUIRE(partial.size() == 2);
    CHECK(partial[0].x > 0.0f);
    CHECK(partial[1].x <= 1.0f);
    CHECK(prepared->slice_text(2, l1.byte_start + 3) == plain.substr(2, l1.byte_start + 3 - 2));
  }

  SUBCASE("multi-byte UTF-8 text preserves valid UTF-8 boundaries") {
    AttributedText text;
    TextSpan span;
    span.text = "Hi 你好 world";
    span.style.font_size = 16.0f;
    text.spans.push_back(span);

    Size sz = engine.measure(text, 0.0f);
    auto prepared = engine.layout(text, sz.width, sz.height, /*include_selection_geometry=*/true);
    REQUIRE(prepared != nullptr);

    // "Hi " (3 bytes) + "你" (3 bytes: [3,6)) + "好" (3 bytes: [6,9)) + " world" (6 bytes: [9,15))
    REQUIRE(prepared->slice_text(3, 9) == "你好");
    auto rects = prepared->selection_rects(3, 9);
    REQUIRE(rects.size() == 1);
    CHECK(rects[0].width > 0.0f);

    // Hit-testing across the whole width never lands on a UTF-8 continuation byte (10xxxxxx)
    std::string plain = text.plain_text();
    for (float x = 0.0f; x <= sz.width + 5.0f; x += 2.0f) {
      uint32_t off = prepared->hit_test(x, sz.height * 0.5f);
      CHECK(off <= plain.size());
      if (off < plain.size()) {
        CHECK((static_cast<unsigned char>(plain[off]) & 0xC0) != 0x80);
      }
    }
  }
}

namespace {

class CountingTextEngine final : public TextEngine {
 public:
  explicit CountingTextEngine(std::shared_ptr<TextEngine> inner) : inner_(std::move(inner)) {}

  Size measure(const AttributedText& text, Points max_width) override {
    ++measure_calls;
    return inner_->measure(text, max_width);
  }

  std::shared_ptr<const PreparedText> layout(const AttributedText& text,
                                             Points width,
                                             Points height,
                                             bool include_selection_geometry = false) override {
    ++layout_calls;
    return inner_->layout(text, width, height, include_selection_geometry);
  }

  std::shared_ptr<const PreparedText> recolor(const std::shared_ptr<const PreparedText>& prev,
                                              const AttributedText& text) override {
    ++recolor_calls;
    return inner_->recolor(prev, text);
  }

  void set_scale_factor(float scale) override { inner_->set_scale_factor(scale); }

  int measure_calls = 0;
  int layout_calls = 0;
  int recolor_calls = 0;

 private:
  std::shared_ptr<TextEngine> inner_;
};

}  // namespace

TEST_CASE("HeadlessEngine + PangoTextEngine: <Text selectable> multi-span drag & double-click without Yoga/Pango") {
  constexpr const char* kSelectableTextApp = R"js(
import { mount } from "cppsh";
import { element, text, prop, append } from "cppsh:rt";

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 420, height: 300, padding: 16, gap: 12 });

  const rich = element("text");
  prop(rich, "selectable", true);
  prop(rich, "selectionColor", "#3b82f655");
  prop(rich, "style", { fontSize: 16 });
  append(rich, text("Hello "));
  const boldSpan = element("span");
  prop(boldSpan, "style", { fontWeight: "bold", color: "#0969da" });
  append(boldSpan, text("wonderful"));
  append(rich, boldSpan);
  append(rich, text(" world!"));
  append(root, rich);

  const plain = element("text");
  prop(plain, "style", { fontSize: 16 });
  append(plain, text("Not selectable"));
  append(root, plain);

  return root;
});
)js";

  auto counting = std::make_shared<CountingTextEngine>(std::make_shared<PangoTextEngine>());
  HeadlessEngine engine(counting, Size{420.0f, 300.0f});
  auto init = engine.load_module(kSelectableTextApp, "selectable_text.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId rich_id = kInvalidNodeId;
  NodeId plain_id = kInvalidNodeId;
  std::shared_ptr<const PreparedText> rich_layout;
  bool saw_selectable_flag = false;

  for (const auto& item : init.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "Hello wonderful world!") {
        rich_id = tl->id;
        rich_layout = tl->layout;
      } else if (tl->layout && tl->layout->content.plain_text() == "Not selectable") {
        plain_id = tl->id;
      }
    }
    if (auto* ts = std::get_if<MountSetTextSelectable>(&item)) {
      if (ts->selectable) saw_selectable_flag = true;
    }
  }
  REQUIRE(rich_id != kInvalidNodeId);
  REQUIRE(plain_id != kInvalidNodeId);
  REQUIRE(rich_layout != nullptr);
  CHECK(saw_selectable_flag);

  auto rich_origin = engine.core().node_viewport_origin(rich_id);
  REQUIRE(rich_origin.has_value());

  const int measures_before = counting->measure_calls;
  const int layouts_before = counting->layout_calls;

  // Locate visual coordinates for "lo wonderful wo" (bytes 3..18)
  auto start_rects = rich_layout->selection_rects(3, 4);
  auto end_rects = rich_layout->selection_rects(17, 18);
  REQUIRE(start_rects.size() == 1);
  REQUIRE(end_rects.size() == 1);
  Points y_mid = start_rects[0].y + start_rects[0].height * 0.5f;
  Points start_x = start_rects[0].x + 0.5f;
  Points end_x = end_rects[0].x + end_rects[0].width - 0.5f;

  // 1. Drag across spans inside <Text selectable>
  PointerEvent down;
  down.x = start_x;
  down.y = y_mid;
  down.client_x = rich_origin->x + start_x;
  down.client_y = rich_origin->y + y_mid;
  down.button = 0;
  down.buttons = 1;
  down.pointer_id = 1;
  down.click_count = 1;

  auto t_down = engine.dispatch_pointer_down(rich_id, down);
  REQUIRE_MESSAGE(t_down.js.ok, t_down.js.error);

  PointerEvent move = down;
  move.x = end_x;
  move.client_x = rich_origin->x + end_x;
  move.button = -1;
  auto t_move = engine.dispatch_pointer_move(rich_id, move);
  REQUIRE_MESSAGE(t_move.js.ok, t_move.js.error);

  bool saw_selection_batch = false;
  int frame_ops = 0;
  int text_layout_ops = 0;
  std::vector<Bounds> emitted_rects;
  Color emitted_color;
  for (const auto& item : t_move.batch.items) {
    if (std::holds_alternative<MountSetFrame>(item)) ++frame_ops;
    if (std::holds_alternative<MountSetTextLayout>(item)) ++text_layout_ops;
    if (auto* sel = std::get_if<MountSetTextSelection>(&item)) {
      if (sel->id == rich_id) {
        saw_selection_batch = true;
        emitted_rects = sel->rects;
        emitted_color = sel->color;
      }
    }
  }
  CHECK(saw_selection_batch);
  CHECK(emitted_rects.size() == 1);
  CHECK(emitted_rects[0].width > 50.0f);
  CHECK(emitted_color == Color::parse("#3b82f655").value());
  CHECK(frame_ops == 0);
  CHECK(text_layout_ops == 0);
  CHECK(counting->measure_calls == measures_before);
  CHECK(counting->layout_calls == layouts_before);
  CHECK(engine.core().selected_text() == "lo wonderful wo");

  PointerEvent up = move;
  up.button = 0;
  up.buttons = 0;
  auto t_up = engine.dispatch_pointer_up(rich_id, up);
  REQUIRE_MESSAGE(t_up.js.ok, t_up.js.error);
  CHECK(engine.core().selected_text() == "lo wonderful wo");

  // 2. Double-click on the bold inline span "wonderful" selects the whole word
  auto word_rects = rich_layout->selection_rects(6, 15);
  REQUIRE(word_rects.size() == 1);
  Points word_mid_x = word_rects[0].x + word_rects[0].width * 0.5f;

  PointerEvent dbl = down;
  dbl.x = word_mid_x;
  dbl.client_x = rich_origin->x + word_mid_x;
  dbl.click_count = 2;
  auto t_dbl = engine.dispatch_pointer_down(rich_id, dbl);
  REQUIRE_MESSAGE(t_dbl.js.ok, t_dbl.js.error);
  CHECK(engine.core().selected_text() == "wonderful");
  CHECK(counting->measure_calls == measures_before);
  CHECK(counting->layout_calls == layouts_before);

  PointerEvent dbl_up = dbl;
  dbl_up.buttons = 0;
  auto t_dbl_up = engine.dispatch_pointer_up(rich_id, dbl_up);
  REQUIRE_MESSAGE(t_dbl_up.js.ok, t_dbl_up.js.error);
  CHECK(engine.core().selected_text() == "wonderful");

  // 3. Clicking on non-selectable <Text> clears active selection and does not select it
  auto plain_origin = engine.core().node_viewport_origin(plain_id);
  REQUIRE(plain_origin.has_value());
  PointerEvent outside;
  outside.x = 10.0f;
  outside.y = 8.0f;
  outside.client_x = plain_origin->x + 10.0f;
  outside.client_y = plain_origin->y + 8.0f;
  outside.button = 0;
  outside.buttons = 1;
  outside.pointer_id = 1;
  outside.click_count = 1;

  auto t_out = engine.dispatch_pointer_down(plain_id, outside);
  REQUIRE_MESSAGE(t_out.js.ok, t_out.js.error);
  CHECK(engine.core().selected_text().empty());
  bool saw_clear = false;
  for (const auto& item : t_out.batch.items) {
    if (auto* sel = std::get_if<MountSetTextSelection>(&item)) {
      if (sel->id == rich_id && sel->rects.empty()) saw_clear = true;
    }
  }
  CHECK(saw_clear);
  CHECK(counting->measure_calls == measures_before);
  CHECK(counting->layout_calls == layouts_before);
}

TEST_CASE("HeadlessEngine + PangoTextEngine: <Selectable> multi-block scope, Ctrl+C copy, Escape clear & unmount") {
  constexpr const char* kSelectableContainerApp = R"js(
import { mount, signal, Selection, Selectable } from "cppsh";
import { element, text, prop, append, insert, cond } from "cppsh:rt";

const showScope = signal(true);
const blockCopy = signal(false);
const actionLog = signal("idle");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 480, height: 400, padding: 16, gap: 10 });
  prop(root, "onKeyDown", (e) => {
    if (blockCopy() && e.ctrl && (e.key === "c" || e.key === "C")) {
      e.preventDefault();
    }
  });

  insert(root, cond(
    () => showScope(),
    () => {
      const scope = element("selectable");
      prop(scope, "selectionColor", "#22c55e44");
      prop(scope, "style", { gap: 6 });

      const t0 = element("text");
      prop(t0, "style", { fontSize: 16 });
      append(t0, text("First line of agent reply"));
      append(scope, t0);

      const nested = element("view");
      prop(nested, "style", { paddingLeft: 8 });
      const t1 = element("text");
      prop(t1, "style", { fontSize: 16 });
      append(t1, text("Second "));
      const bold = element("span");
      prop(bold, "style", { fontWeight: "bold" });
      append(bold, text("bold"));
      append(t1, bold);
      append(t1, text(" line"));
      append(nested, t1);
      append(scope, nested);

      const t2 = element("text");
      prop(t2, "style", { fontSize: 16 });
      append(t2, text("Third line here"));
      append(scope, t2);

      return scope;
    }
  ));

  const outside = element("text");
  prop(outside, "selectable", true);
  prop(outside, "style", { fontSize: 16 });
  append(outside, text("Outside block"));
  append(root, outside);

  const copyBtn = element("view");
  prop(copyBtn, "onPress", () => {
    const txt = Selection.getText();
    Selection.copy().then((copied) => {
      actionLog.set(`copied:${txt}|${copied}`);
    });
  });
  append(root, copyBtn);

  const clearBtn = element("view");
  prop(clearBtn, "onPress", () => {
    Selection.clear();
    actionLog.set(`cleared:${Selection.getText()}`);
  });
  append(root, clearBtn);

  const toggleBlockBtn = element("view");
  prop(toggleBlockBtn, "onPress", () => {
    blockCopy.update((v) => !v);
  });
  append(root, toggleBlockBtn);

  const unmountBtn = element("view");
  prop(unmountBtn, "onPress", () => {
    showScope.set(false);
  });
  append(root, unmountBtn);

  // Also verify Selectable component function export exists
  if (typeof Selectable !== "function") {
    throw new Error("Selectable export missing");
  }

  const status = element("text");
  insert(status, () => actionLog());
  append(root, status);

  return root;
});
)js";

  auto counting = std::make_shared<CountingTextEngine>(std::make_shared<PangoTextEngine>());
  HeadlessEngine engine(counting, Size{480.0f, 400.0f});
  auto init = engine.load_module(kSelectableContainerApp, "selectable_container.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId t0_id = kInvalidNodeId;
  NodeId t1_id = kInvalidNodeId;
  NodeId t2_id = kInvalidNodeId;
  NodeId outside_id = kInvalidNodeId;
  NodeId status_id = kInvalidNodeId;
  std::vector<NodeId> press_buttons;
  std::shared_ptr<const PreparedText> t0_layout;
  std::shared_ptr<const PreparedText> t2_layout;

  for (const auto& item : init.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (!tl->layout) continue;
      std::string pt = tl->layout->content.plain_text();
      if (pt == "First line of agent reply") {
        t0_id = tl->id;
        t0_layout = tl->layout;
      } else if (pt == "Second bold line") {
        t1_id = tl->id;
      } else if (pt == "Third line here") {
        t2_id = tl->id;
        t2_layout = tl->layout;
      } else if (pt == "Outside block") {
        outside_id = tl->id;
      } else if (pt == "idle") {
        status_id = tl->id;
      }
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) {
        press_buttons.push_back(m->id);
      }
    }
  }

  REQUIRE(t0_id != kInvalidNodeId);
  REQUIRE(t1_id != kInvalidNodeId);
  REQUIRE(t2_id != kInvalidNodeId);
  REQUIRE(outside_id != kInvalidNodeId);
  REQUIRE(status_id != kInvalidNodeId);
  REQUIRE(press_buttons.size() == 4);
  NodeId copy_btn = press_buttons[0];
  NodeId clear_btn = press_buttons[1];
  NodeId toggle_block_btn = press_buttons[2];
  NodeId unmount_btn = press_buttons[3];

  auto t0_orig = engine.core().node_viewport_origin(t0_id);
  auto t2_orig = engine.core().node_viewport_origin(t2_id);
  auto out_orig = engine.core().node_viewport_origin(outside_id);
  REQUIRE(t0_orig.has_value());
  REQUIRE(t2_orig.has_value());
  REQUIRE(out_orig.has_value());

  const int measures_before = counting->measure_calls;
  const int layouts_before = counting->layout_calls;

  // "First line of " is 14 bytes -> "agent reply" starts at 14
  auto r0 = t0_layout->selection_rects(14, 15);
  // "Third" is 5 bytes -> byte 4..5 is 'd'
  auto r2 = t2_layout->selection_rects(4, 5);
  REQUIRE(r0.size() == 1);
  REQUIRE(r2.size() == 1);

  PointerEvent down;
  down.x = r0[0].x + 0.5f;
  down.y = r0[0].y + r0[0].height * 0.5f;
  down.client_x = t0_orig->x + down.x;
  down.client_y = t0_orig->y + down.y;
  down.button = 0;
  down.buttons = 1;
  down.pointer_id = 1;

  REQUIRE(engine.dispatch_pointer_down(t0_id, down).js.ok);

  PointerEvent move;
  move.x = r2[0].x + r2[0].width - 0.5f;
  move.y = r2[0].y + r2[0].height * 0.5f;
  move.client_x = t2_orig->x + move.x;
  move.client_y = t2_orig->y + move.y;
  move.button = -1;
  move.buttons = 1;
  move.pointer_id = 1;

  auto t_move = engine.dispatch_pointer_move(t2_id, move);
  REQUIRE_MESSAGE(t_move.js.ok, t_move.js.error);

  bool hl_t0 = false, hl_t1 = false, hl_t2 = false, hl_out = false;
  for (const auto& item : t_move.batch.items) {
    CHECK_FALSE(std::holds_alternative<MountSetFrame>(item));
    CHECK_FALSE(std::holds_alternative<MountSetTextLayout>(item));
    if (auto* sel = std::get_if<MountSetTextSelection>(&item)) {
      if (sel->id == t0_id && !sel->rects.empty()) {
        hl_t0 = true;
        CHECK(sel->color == Color::parse("#22c55e44").value());
      }
      if (sel->id == t1_id && !sel->rects.empty()) hl_t1 = true;
      if (sel->id == t2_id && !sel->rects.empty()) hl_t2 = true;
      if (sel->id == outside_id && !sel->rects.empty()) hl_out = true;
    }
  }
  CHECK(hl_t0);
  CHECK(hl_t1);
  CHECK(hl_t2);
  CHECK_FALSE(hl_out);
  CHECK(engine.core().selected_text() == "agent reply\nSecond bold line\nThird");
  CHECK(counting->measure_calls == measures_before);
  CHECK(counting->layout_calls == layouts_before);

  // Dragging further down over "Outside block" stays strictly scoped to <Selectable>
  PointerEvent past = move;
  past.client_x = out_orig->x + 30.0f;
  past.client_y = out_orig->y + 10.0f;
  auto t_past = engine.dispatch_pointer_move(outside_id, past);
  REQUIRE(t_past.js.ok);
  CHECK(engine.core().selected_text() == "agent reply\nSecond bold line\nThird line here");
  for (const auto& item : t_past.batch.items) {
    if (auto* sel = std::get_if<MountSetTextSelection>(&item)) {
      CHECK(sel->id != outside_id);
    }
  }

  PointerEvent up = past;
  up.button = 0;
  up.buttons = 0;
  REQUIRE(engine.dispatch_pointer_up(outside_id, up).js.ok);

  // Ctrl+C copies selected UTF-8 text to clipboard
  KeyEvent ctrl_c;
  ctrl_c.key = "c";
  ctrl_c.ctrl = true;
  auto t_copy = engine.dispatch_key_down(ctrl_c);
  REQUIRE_MESSAGE(t_copy.js.ok, t_copy.js.error);
  CHECK(engine.clipboard_text() == "agent reply\nSecond bold line\nThird line here");

  // Selection.copy() from JS also works
  auto t_js_copy = engine.dispatch_press(copy_btn);
  REQUIRE_MESSAGE(t_js_copy.js.ok, t_js_copy.js.error);
  CHECK(engine.core().node_plain_text(status_id) ==
        "copied:agent reply\nSecond bold line\nThird line here|agent reply\nSecond bold line\nThird line here");

  // Escape clears selection with zero Yoga layout / Pango shaping
  KeyEvent esc;
  esc.key = "Escape";
  auto t_esc = engine.dispatch_key_down(esc);
  REQUIRE_MESSAGE(t_esc.js.ok, t_esc.js.error);
  CHECK(engine.core().selected_text().empty());
  int cleared_count = 0;
  for (const auto& item : t_esc.batch.items) {
    CHECK_FALSE(std::holds_alternative<MountSetFrame>(item));
    CHECK_FALSE(std::holds_alternative<MountSetTextLayout>(item));
    if (auto* sel = std::get_if<MountSetTextSelection>(&item)) {
      if ((sel->id == t0_id || sel->id == t1_id || sel->id == t2_id) && sel->rects.empty()) {
        ++cleared_count;
      }
    }
  }
  CHECK(cleared_count == 3);

  // Reverse drag (from T2 up to T0) + preventDefault() on Ctrl+C does NOT overwrite clipboard
  PointerEvent rev_down = move;
  rev_down.button = 0;
  rev_down.buttons = 1;
  REQUIRE(engine.dispatch_pointer_down(t2_id, rev_down).js.ok);
  PointerEvent rev_move = down;
  rev_move.button = -1;
  REQUIRE(engine.dispatch_pointer_move(t0_id, rev_move).js.ok);
  PointerEvent rev_up = rev_move;
  rev_up.button = 0;
  rev_up.buttons = 0;
  REQUIRE(engine.dispatch_pointer_up(t0_id, rev_up).js.ok);
  CHECK(engine.core().selected_text() == "agent reply\nSecond bold line\nThird");

  REQUIRE(engine.dispatch_press(toggle_block_btn).js.ok);  // Enable preventDefault on Ctrl+C
  auto t_blocked = engine.dispatch_key_down(ctrl_c);
  REQUIRE(t_blocked.js.ok);
  CHECK(t_blocked.default_prevented);
  // Clipboard still has previous text!
  CHECK(engine.clipboard_text() == "agent reply\nSecond bold line\nThird line here");

  // Selection.clear() from JS clears selection
  auto t_js_clear = engine.dispatch_press(clear_btn);
  REQUIRE_MESSAGE(t_js_clear.js.ok, t_js_clear.js.error);
  CHECK(engine.core().selected_text().empty());
  CHECK(engine.core().node_plain_text(status_id) == "cleared:");

  // Unmounting active <Selectable> clears selection cleanly
  REQUIRE(engine.dispatch_pointer_down(t0_id, down).js.ok);
  REQUIRE(engine.dispatch_pointer_move(t2_id, move).js.ok);
  REQUIRE_FALSE(engine.core().selected_text().empty());
  auto t_unmount = engine.dispatch_press(unmount_btn);
  REQUIRE_MESSAGE(t_unmount.js.ok, t_unmount.js.error);
  CHECK(engine.core().selected_text().empty());
  CHECK_FALSE(engine.core().has_selection());
}

TEST_CASE("Engine (dual-thread): scoped text selection, async ClipboardBackend copy & Escape clear") {
  constexpr const char* kDualSelectApp = R"js(
import { mount } from "cppsh";
import { element, text, prop, append } from "cppsh:rt";

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 240, padding: 12 });

  const scope = element("selectable");
  const t = element("text");
  prop(t, "style", { fontSize: 16 });
  append(t, text("Copy this snippet"));
  append(scope, t);
  append(root, scope);

  return root;
});
)js";

  std::mutex mu;
  std::condition_variable cv;
  NodeId text_id = kInvalidNodeId;
  std::shared_ptr<const PreparedText> layout;
  Bounds text_frame;
  std::vector<Bounds> latest_sel_rects;
  bool got_sel_update = false;
  std::string copied_to_platform;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.initial_viewport = Size{400.0f, 240.0f};
  cfg.text_engine_factory = []() { return std::make_shared<PangoTextEngine>(); };
  cfg.clipboard.write_text = [&](std::string text, std::function<void(NativeAsyncResult)> done) {
    {
      std::lock_guard lock(mu);
      copied_to_platform = text;
    }
    cv.notify_all();
    if (done) done(NativeAsyncResult::resolve(NativeValue(nullptr)));
  };
  cfg.on_mount = [&](MountBatch b) {
    {
      std::lock_guard lock(mu);
      for (const auto& item : b.items) {
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout && tl->layout->content.plain_text() == "Copy this snippet") {
            text_id = tl->id;
            layout = tl->layout;
          }
        } else if (auto* fr = std::get_if<MountSetFrame>(&item)) {
          if (fr->id == text_id) text_frame = fr->frame;
        } else if (auto* sel = std::get_if<MountSetTextSelection>(&item)) {
          if (sel->id == text_id) {
            latest_sel_rects = sel->rects;
            got_sel_update = true;
          }
        }
      }
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    std::lock_guard lock(mu);
    errors.push_back(std::move(err));
  };

  {
    Engine engine(std::move(cfg));
    engine.load_module(kDualSelectApp, "dual_select.js");

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(3), [&]() {
        return text_id != kInvalidNodeId && layout != nullptr;
      }));
    }

    // Double-click "snippet" (bytes 10..17)
    auto word_r = layout->selection_rects(10, 17);
    REQUIRE(word_r.size() == 1);
    PointerEvent dbl;
    dbl.x = word_r[0].x + word_r[0].width * 0.5f;
    dbl.y = word_r[0].y + word_r[0].height * 0.5f;
    dbl.client_x = 12.0f + dbl.x;
    dbl.client_y = 12.0f + dbl.y;
    dbl.button = 0;
    dbl.buttons = 1;
    dbl.click_count = 2;
    engine.dispatch_pointer_down(text_id, dbl);

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(3), [&]() {
        return got_sel_update && !latest_sel_rects.empty();
      }));
    }

    KeyEvent ctrl_c;
    ctrl_c.key = "c";
    ctrl_c.ctrl = true;
    engine.dispatch_key_down(ctrl_c);

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(3), [&]() {
        return copied_to_platform == "snippet";
      }));
    }

    // Escape clears selection highlight
    KeyEvent esc;
    esc.key = "Escape";
    engine.dispatch_key_down(esc);

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(3), [&]() {
        return latest_sel_rects.empty();
      }));
    }
  }

  CHECK(errors.empty());
  // Verify CppshView selection API symbols link cleanly (used by CppshSurface on GTK main thread)
  CHECK(cppsh::linux_platform::cppsh_view_is_text_selectable(nullptr) == false);
}

TEST_CASE("HeadlessEngine + PangoTextEngine: template/clone-hoisted <Text> inside <Selectable>") {
  constexpr const char* kClonedSelectableApp = R"js(
import { mount } from "cppsh";
import { element, template, clone, prop, append } from "cppsh:rt";

const tmplLine1 = template(["text", { fontSize: 16 }, "Cloned line one"]);
const tmplLine2 = template(["text", { fontSize: 16 }, "Cloned ", ["text", { fontWeight: "bold" }, "line two"]]);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 240, padding: 10 });

  const scope = element("selectable");
  prop(scope, "style", { gap: 4 });
  append(scope, clone(tmplLine1));
  append(scope, clone(tmplLine2));
  append(root, scope);

  return root;
});
)js";

  HeadlessEngine engine(std::make_shared<PangoTextEngine>(), Size{400.0f, 240.0f});
  auto init = engine.load_module(kClonedSelectableApp, "cloned_selectable.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId l1_id = kInvalidNodeId;
  NodeId l2_id = kInvalidNodeId;
  int selectable_flags = 0;
  for (const auto& item : init.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (!tl->layout) continue;
      if (tl->layout->content.plain_text() == "Cloned line one") l1_id = tl->id;
      if (tl->layout->content.plain_text() == "Cloned line two") l2_id = tl->id;
    }
    if (auto* ts = std::get_if<MountSetTextSelectable>(&item)) {
      if (ts->selectable) ++selectable_flags;
    }
  }
  REQUIRE(l1_id != kInvalidNodeId);
  REQUIRE(l2_id != kInvalidNodeId);
  CHECK(selectable_flags == 2);

  auto o1 = engine.core().node_viewport_origin(l1_id);
  auto o2 = engine.core().node_viewport_origin(l2_id);
  REQUIRE(o1.has_value());
  REQUIRE(o2.has_value());

  PointerEvent down;
  down.x = 0.0f;
  down.y = 8.0f;
  down.client_x = o1->x;
  down.client_y = o1->y + 8.0f;
  down.button = 0;
  down.buttons = 1;
  REQUIRE(engine.dispatch_pointer_down(l1_id, down).js.ok);

  PointerEvent move = down;
  move.x = 300.0f;
  move.y = 8.0f;
  move.client_x = o2->x + 300.0f;
  move.client_y = o2->y + 8.0f;
  move.button = -1;
  REQUIRE(engine.dispatch_pointer_move(l2_id, move).js.ok);

  CHECK(engine.core().selected_text() == "Cloned line one\nCloned line two");
}

TEST_CASE("Dynamic <Text selectable> toggle lazily builds selection geometry on demand") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, bindProp, append } from "cppsh:rt";

const canSelect = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 120, padding: 8 });

  const t = element("text");
  bindProp(t, "selectable", () => canSelect());
  prop(t, "style", { fontSize: 16 });
  append(t, text("Lazy geometry test"));
  append(root, t);

  const btn = element("view");
  prop(btn, "onPress", () => canSelect.set(true));
  append(root, btn);

  return root;
});
)js";

  HeadlessEngine engine(std::make_shared<PangoTextEngine>(), Size{320.0f, 120.0f});
  auto init = engine.load_module(kBundle, "lazy_sel.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId text_id = kInvalidNodeId;
  NodeId btn_id = kInvalidNodeId;
  bool initial_has_geom = true;
  for (const auto& item : init.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      text_id = tl->id;
      if (tl->layout) initial_has_geom = tl->layout->has_selection_geometry;
    }
    if (auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) btn_id = em->id;
    }
  }
  REQUIRE(text_id != kInvalidNodeId);
  REQUIRE(btn_id != kInvalidNodeId);
  // Non-selectable text must NOT populate selection geometry on initial mount
  CHECK(initial_has_geom == false);

  // Toggling selectable -> true lazily upgrades PreparedText with selection geometry
  auto t_en = engine.dispatch_press(btn_id);
  REQUIRE_MESSAGE(t_en.js.ok, t_en.js.error);
  bool upgraded_has_geom = false;
  for (const auto& item : t_en.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->id == text_id && tl->layout) {
        upgraded_has_geom = tl->layout->has_selection_geometry;
      }
    }
  }
  CHECK(upgraded_has_geom == true);

  // Double-click now selects "Lazy" cleanly
  auto orig = engine.core().node_viewport_origin(text_id);
  REQUIRE(orig.has_value());
  PointerEvent dbl;
  dbl.x = 10.0f;
  dbl.y = 8.0f;
  dbl.client_x = orig->x + 10.0f;
  dbl.client_y = orig->y + 8.0f;
  dbl.button = 0;
  dbl.buttons = 1;
  dbl.click_count = 2;
  REQUIRE(engine.dispatch_pointer_down(text_id, dbl, 2).js.ok);
  CHECK(engine.core().selected_text() == "Lazy");
}
