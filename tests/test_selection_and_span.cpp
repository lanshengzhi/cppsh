#include "cppsh/core/core.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

using namespace cppsh;
using cppsh::linux_platform::PangoTextEngine;

namespace {

constexpr const char* kSpanBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const clicked = signal("none");
const selInfo = signal("");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300, padding: 10 });

  const status = element("text");
  prop(status, "style", { fontSize: 12 });
  bindProp(status, "children", () => clicked() + "|" + selInfo());
  append(root, status);

  const para = element("text");
  prop(para, "style", { fontSize: 16, color: "#111111" });
  append(para, "Click ");

  const span = element("text");
  prop(span, "style", {
    color: "#0969da",
    backgroundColor: "#e8f0fe",
    borderRadius: 4,
    paddingHorizontal: 4,
  });
  prop(span, "hoverStyle", { color: "#ff0000" });
  prop(span, "onPress", () => clicked.set("span-hit"));
  append(span, "foo.ts");
  append(para, span);
  append(para, " now");
  append(root, para);

  const sel = element("selectable");
  prop(sel, "onSelectionChange", (ev) => {
    selInfo.set(`${ev.text}@${ev.bounds ? Math.round(ev.bounds.x) : -1}:${ev.dragging}`);
  });
  const selText = element("text");
  prop(selText, "style", { fontSize: 16 });
  append(selText, "Hello world");
  append(sel, selText);
  append(root, sel);

  return root;
});
)js";

}  // namespace

TEST_CASE("Inline <Span onPress> hit-testing and padded rounded background") {
  HeadlessEngine engine(std::make_shared<PangoTextEngine>(), Size{400.0f, 300.0f});
  auto init = engine.load_module(kSpanBundle, "span.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId para = kInvalidNodeId;
  std::shared_ptr<const PreparedText> layout;
  for (const auto& item : init.batch.items) {
    if (auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && !tx->layout->content.spans.empty() &&
          tx->layout->content.spans.size() >= 3) {
        para = tx->id;
        layout = tx->layout;
      }
    }
  }
  REQUIRE(para != kInvalidNodeId);
  REQUIRE(layout != nullptr);
  REQUIRE(layout->span_ranges.size() >= 2);

  // Span background run carries pill padding & radius.
  bool saw_pill_run = false;
  for (const auto& r : layout->runs) {
    if (r.bg_radius == doctest::Approx(4.0f) && r.bg_padding_x == doctest::Approx(4.0f)) {
      saw_pill_run = true;
    }
  }
  CHECK(saw_pill_run);

  // Find a point inside the middle of the "foo.ts" span (bytes [6, 12)).
  const auto& sr = layout->span_ranges[1];
  REQUIRE(sr.start_byte == 6);
  REQUIRE(sr.end_byte == 12);
  Points hit_x = 0, hit_y = 0;
  for (const auto& ln : layout->lines) {
    if (ln.byte_start <= sr.start_byte && ln.byte_end >= sr.end_byte) {
      hit_y = ln.y + ln.height * 0.5f;
      break;
    }
  }
  for (const auto& cl : layout->clusters) {
    if (cl.byte_start >= sr.start_byte && cl.byte_end <= sr.end_byte) {
      hit_x = cl.x + cl.width * 0.5f;
      break;
    }
  }
  REQUIRE(layout->hit_test(hit_x, hit_y) >= sr.start_byte);
  REQUIRE(layout->hit_test(hit_x, hit_y) < sr.end_byte);

  auto res = engine.dispatch_span_press(para, hit_x, hit_y);
  REQUIRE_MESSAGE(res.js.ok, res.js.error);
  bool saw_hit = false;
  for (const auto& item : res.batch.items) {
    if (auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && tx->layout->content.plain_text().find("span-hit|") != std::string::npos) {
        saw_hit = true;
      }
    }
  }
  CHECK(saw_hit);

  // Hovering the inline <Span> recolors it with 0 Yoga layout frames; leaving restores base color.
  bool saw_span_hover_mask = false;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item); m && m->id == para) {
      saw_span_hover_mask = m->mask.has(EventMask::kSpanHover);
    }
  }
  CHECK(saw_span_hover_mask);

  auto shov = engine.dispatch_span_hover(para, hit_x, hit_y, true);
  int hov_frames = 0;
  bool saw_red_span = false;
  for (const auto& item : shov.batch.items) {
    if (std::get_if<MountSetFrame>(&item)) ++hov_frames;
    if (auto* tx = std::get_if<MountSetTextLayout>(&item); tx && tx->id == para && tx->layout) {
      for (const auto& r : tx->layout->runs) {
        if (r.color == Color::rgba(1.0f, 0.0f, 0.0f, 1.0f)) saw_red_span = true;
      }
    }
  }
  CHECK(hov_frames == 0);
  CHECK(saw_red_span);

  // Moving to trailing whitespace outside the line clears span hover.
  auto slev = engine.dispatch_span_hover(para, 390.0f, hit_y, true);
  bool restored_blue = false;
  for (const auto& item : slev.batch.items) {
    if (auto* tx = std::get_if<MountSetTextLayout>(&item); tx && tx->id == para && tx->layout) {
      for (const auto& r : tx->layout->runs) {
        if (r.bg_radius == doctest::Approx(4.0f) && r.color != Color::rgba(1.0f, 0.0f, 0.0f, 1.0f)) {
          restored_blue = true;
        }
      }
    }
  }
  CHECK(restored_blue);
}

TEST_CASE("<Selectable onSelectionChange> reports selected text, viewport bounds, and clear") {
  HeadlessEngine engine(std::make_shared<PangoTextEngine>(), Size{400.0f, 300.0f});
  auto init = engine.load_module(kSpanBundle, "span.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  // Locate the "Hello world" text block inside the <Selectable>.
  NodeId sel_text = kInvalidNodeId;
  std::shared_ptr<const PreparedText> sel_layout;
  for (const auto& item : init.batch.items) {
    if (auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && tx->layout->content.plain_text() == "Hello world") {
        sel_text = tx->id;
        sel_layout = tx->layout;
      }
    }
  }
  REQUIRE(sel_text != kInvalidNodeId);
  REQUIRE(sel_layout != nullptr);

  // Drag from start of "Hello" to end of "Hello" (byte 0..5).
  Points x0 = sel_layout->clusters[0].x + sel_layout->clusters[0].width * 0.25f;
  Points y0 = sel_layout->lines[0].y + sel_layout->lines[0].height * 0.5f;
  Points x1 = sel_layout->clusters[4].x + sel_layout->clusters[4].width * 0.75f;

  auto down = engine.dispatch_pointer_down(sel_text, PointerEvent{.x = x0, .y = y0, .client_x = x0 + 10.0f, .client_y = y0 + 40.0f, .button = 0, .click_count = 1});
  auto move = engine.dispatch_pointer_move(sel_text, PointerEvent{.x = x1, .y = y0, .client_x = x1 + 10.0f, .client_y = y0 + 40.0f, .button = 0});
  auto up = engine.dispatch_pointer_up(sel_text, PointerEvent{.x = x1, .y = y0, .client_x = x1 + 10.0f, .client_y = y0 + 40.0f, .button = 0});

  bool saw_hello = false;
  for (const auto& item : up.batch.items) {
    if (auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && tx->layout->content.plain_text().find("Hello@") != std::string::npos) {
        saw_hello = true;
      }
    }
  }
  CHECK(saw_hello);
  (void)down;
  (void)move;

  // Clearing the selection hides the toolbar (empty text callback).
  auto cleared = engine.clear_selection();
  bool saw_clear = false;
  for (const auto& item : cleared.items) {
    if (auto* tx = std::get_if<MountSetTextLayout>(&item)) {
      if (tx->layout && tx->layout->content.plain_text().find("|none") != std::string::npos) {
        saw_clear = true;
      }
    }
  }
  CHECK(saw_clear);
}
