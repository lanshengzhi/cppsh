#include "cppsh/core/core.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/cppsh_view.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

using namespace cppsh;

TEST_CASE("Cursor style: all desktop cursor shapes decode and update without Yoga layout") {
  constexpr const char* kCursorBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, template, clone } from "cppsh:rt";

const activeCursor = signal("col-resize");
const tmpl = template(["view", { width: 8, height: 100, cursor: "row-resize" }]);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300, flexDirection: "row" });

  const divider = element("view");
  prop(divider, "onPress", () => {
    const order = [
      "default",
      "pointer",
      "text",
      "col-resize",
      "row-resize",
      "grab",
      "grabbing",
      "not-allowed",
      "auto",
    ];
    const idx = order.indexOf(activeCursor());
    activeCursor.set(order[(idx + 1) % order.length]);
  });
  bindProp(divider, "style", () => ({
    width: 6,
    height: 300,
    cursor: activeCursor(),
  }));
  append(root, divider);

  const staticRowDivider = clone(tmpl);
  append(root, staticRowDivider);

  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kCursorBundle, "cursor.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId divider_id = kInvalidNodeId;
  bool saw_col_resize = false;
  bool saw_row_resize_template = false;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) divider_id = m->id;
    }
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->style.cursor == Cursor::ColResize) saw_col_resize = true;
      if (st->style.cursor == Cursor::RowResize) saw_row_resize_template = true;
    }
  }
  REQUIRE(divider_id != kInvalidNodeId);
  CHECK(saw_col_resize);
  CHECK(saw_row_resize_template);

  // Cycle through remaining cursor values: col-resize -> row-resize -> grab -> grabbing ->
  // not-allowed -> auto -> default -> pointer -> text
  const std::vector<Cursor> expected = {
      Cursor::RowResize,
      Cursor::Grab,
      Cursor::Grabbing,
      Cursor::NotAllowed,
      Cursor::Auto,
      Cursor::Default,
      Cursor::Pointer,
      Cursor::Text,
  };

  for (Cursor exp : expected) {
    auto turn = engine.dispatch_press(divider_id);
    REQUIRE_MESSAGE(turn.js.ok, turn.js.error);

    int frame_updates = 0;
    int style_updates = 0;
    Cursor observed = Cursor::Auto;
    for (const auto& item : turn.batch.items) {
      if (std::holds_alternative<MountSetFrame>(item)) ++frame_updates;
      if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
        if (st->id == divider_id) {
          ++style_updates;
          observed = st->style.cursor;
        }
      }
    }
    CHECK(frame_updates == 0);  // Cursor change MUST NOT trigger Yoga layout!
    CHECK(style_updates == 1);
    CHECK(observed == exp);
  }

  // Direct Core invariant check: changing only cursor preserves Style::layout_equals
  Style a;
  a.width = Dimension::points(10.0f);
  a.view.cursor = Cursor::Grab;
  Style b = a;
  b.view.cursor = Cursor::Grabbing;
  CHECK(a.layout_equals(b));
  CHECK_FALSE(a.view == b.view);

  // GTK cursor name mapping check
  CHECK(linux_platform::cppsh_cursor_to_gtk_name(Cursor::Auto) == nullptr);
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::Default)) == "default");
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::Pointer)) == "pointer");
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::Text)) == "text");
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::ColResize)) == "col-resize");
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::RowResize)) == "row-resize");
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::Grab)) == "grab");
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::Grabbing)) == "grabbing");
  CHECK(std::string(linux_platform::cppsh_cursor_to_gtk_name(Cursor::NotAllowed)) == "not-allowed");
}

TEST_CASE("ContextMenu: dispatches local/viewport coordinates and modifiers, cleans up on unmount") {
  constexpr const char* kContextMenuBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, append, insert, cond } from "cppsh:rt";

const showTarget = signal(true);
const summary = signal("none");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300 });
  prop(root, "onPress", () => showTarget.set(false));

  const status = element("text");
  insert(status, () => summary());
  append(root, status);

  insert(root, cond(
    () => showTarget(),
    () => {
      const box = element("view");
      prop(box, "style", { width: 120, height: 80 });
      prop(box, "onContextMenu", (e) => {
        summary.set(
          `${e.x},${e.y}|${e.clientX},${e.clientY}|${e.ctrl},${e.shift},${e.alt},${e.meta}`
        );
      });
      return box;
    }
  ));

  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kContextMenuBundle, "context_menu.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId root_id = kInvalidNodeId;
  NodeId target_id = kInvalidNodeId;
  NodeId status_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) root_id = m->id;
      if (m->mask.has(EventMask::kContextMenu)) target_id = m->id;
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "none") status_id = tl->id;
    }
  }
  REQUIRE(root_id != kInvalidNodeId);
  REQUIRE(target_id != kInvalidNodeId);
  REQUIRE(status_id != kInvalidNodeId);

  ContextMenuEvent ev;
  ev.x = 12.5f;
  ev.y = 34.0f;
  ev.client_x = 112.5f;
  ev.client_y = 234.0f;
  ev.ctrl = true;
  ev.shift = false;
  ev.alt = true;
  ev.meta = false;

  auto turn1 = engine.dispatch_context_menu(target_id, ev);
  REQUIRE_MESSAGE(turn1.js.ok, turn1.js.error);
  CHECK(engine.core().node_plain_text(status_id) == "12.5,34|112.5,234|true,false,true,false");

  // Unmount target -> handler released cleanly; dispatching to stale id is a safe no-op
  auto turn2 = engine.dispatch_press(root_id);
  REQUIRE_MESSAGE(turn2.js.ok, turn2.js.error);
  ev.x = 99.0f;
  auto turn3 = engine.dispatch_context_menu(target_id, ev);
  REQUIRE_MESSAGE(turn3.js.ok, turn3.js.error);
  CHECK(engine.core().node_plain_text(status_id) == "12.5,34|112.5,234|true,false,true,false");
}

TEST_CASE("Pointer capture: routes move/up to capturing divider with local coords until release") {
  constexpr const char* kSplitPaneBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, insert } from "cppsh:rt";

const dragging = signal(false);
const log = signal("");
const rightMoves = signal(0);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 600, height: 400, flexDirection: "row" });

  const leftPane = element("view");
  prop(leftPane, "style", { width: 200, height: 400 });
  const status = element("text");
  insert(status, () => `${log()}|right:${rightMoves()}`);
  append(leftPane, status);
  append(root, leftPane);

  const divider = element("view");
  bindProp(divider, "style", () => ({
    width: 6,
    height: 400,
    cursor: dragging() ? "grabbing" : "col-resize",
  }));
  prop(divider, "onPointerDown", (e) => {
    e.setPointerCapture();
    dragging.set(true);
    log.set(
      `down:${e.x},${e.y}@${e.clientX},${e.clientY}:b=${e.button},bs=${e.buttons},id=${e.pointerId},sh=${e.shift},cap=${e.hasPointerCapture()}`
    );
  });
  prop(divider, "onPointerMove", (e) => {
    log.set(
      `move:${e.x},${e.y}@${e.clientX},${e.clientY}:b=${e.button},bs=${e.buttons},cap=${e.hasPointerCapture()}`
    );
  });
  prop(divider, "onPointerUp", (e) => {
    const hadCap = e.hasPointerCapture();
    dragging.set(false);
    log.set(
      `up:${e.x},${e.y}@${e.clientX},${e.clientY}:b=${e.button},bs=${e.buttons},cap=${hadCap}`
    );
  });
  append(root, divider);

  const rightPane = element("view");
  prop(rightPane, "style", { flex: 1, height: 400 });
  prop(rightPane, "onPointerMove", () => {
    rightMoves.update((n) => n + 1);
  });
  append(root, rightPane);

  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{600.0f, 400.0f});
  auto init = engine.load_module(kSplitPaneBundle, "split_pane.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId divider_id = kInvalidNodeId;
  NodeId right_id = kInvalidNodeId;
  NodeId status_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPointerDown)) {
        divider_id = m->id;
        CHECK(m->mask.has(EventMask::kPointerMove));
        CHECK(m->mask.has(EventMask::kPointerUp));
      } else if (m->mask.has(EventMask::kPointerMove)) {
        right_id = m->id;
      }
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "|right:0") status_id = tl->id;
    }
  }
  REQUIRE(divider_id != kInvalidNodeId);
  REQUIRE(right_id != kInvalidNodeId);
  REQUIRE(status_id != kInvalidNodeId);

  // Confirm divider layout origin is (200, 0)
  auto div_origin = engine.core().node_viewport_origin(divider_id);
  REQUIRE(div_origin.has_value());
  CHECK(div_origin->x == doctest::Approx(200.0f));
  CHECK(div_origin->y == doctest::Approx(0.0f));

  // 1. PointerDown on divider -> acquires pointer capture & switches cursor to grabbing
  PointerEvent down;
  down.x = 3.0f;
  down.y = 40.0f;
  down.client_x = 203.0f;
  down.client_y = 40.0f;
  down.button = 0;
  down.buttons = 1;
  down.pointer_id = 1;
  down.shift = true;

  auto t1 = engine.dispatch_pointer_down(divider_id, down);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK(engine.core().node_plain_text(status_id) ==
        "down:3,40@203,40:b=0,bs=1,id=1,sh=true,cap=true|right:0");

  bool saw_capture_acquire = false;
  bool saw_grabbing_cursor = false;
  for (const auto& item : t1.batch.items) {
    if (auto* cap = std::get_if<MountSetPointerCapture>(&item)) {
      if (cap->id == divider_id && cap->pointer_id == 1 && cap->captured) {
        saw_capture_acquire = true;
      }
    }
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->id == divider_id && st->style.cursor == Cursor::Grabbing) {
        saw_grabbing_cursor = true;
      }
    }
  }
  CHECK(saw_capture_acquire);
  CHECK(saw_grabbing_cursor);

  // 2. PointerMove over rightPane -> MUST route to divider with local coords (350-200=150, 55)
  PointerEvent move;
  move.x = 144.0f;
  move.y = 55.0f;
  move.client_x = 350.0f;
  move.client_y = 55.0f;
  move.button = -1;
  move.buttons = 1;
  move.pointer_id = 1;

  auto t2 = engine.dispatch_pointer_move(right_id, move);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(engine.core().node_plain_text(status_id) ==
        "move:150,55@350,55:b=-1,bs=1,cap=true|right:0");

  // 3. PointerUp over rightPane -> routes to divider, sees cap=true during handler, then auto-releases!
  PointerEvent up;
  up.x = 144.0f;
  up.y = 55.0f;
  up.client_x = 350.0f;
  up.client_y = 55.0f;
  up.button = 0;
  up.buttons = 0;
  up.pointer_id = 1;

  auto t3 = engine.dispatch_pointer_up(right_id, up);
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  CHECK(engine.core().node_plain_text(status_id) ==
        "up:150,55@350,55:b=0,bs=0,cap=true|right:0");

  bool saw_capture_release = false;
  bool saw_col_resize_restored = false;
  for (const auto& item : t3.batch.items) {
    if (auto* cap = std::get_if<MountSetPointerCapture>(&item)) {
      if (cap->id == divider_id && cap->pointer_id == 1 && !cap->captured) {
        saw_capture_release = true;
      }
    }
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->id == divider_id && st->style.cursor == Cursor::ColResize) {
        saw_col_resize_restored = true;
      }
    }
  }
  CHECK(saw_capture_release);
  CHECK(saw_col_resize_restored);

  // 4. Subsequent move over rightPane now routes to rightPane (capture released!)
  move.buttons = 0;
  auto t4 = engine.dispatch_pointer_move(right_id, move);
  REQUIRE_MESSAGE(t4.js.ok, t4.js.error);
  CHECK(engine.core().node_plain_text(status_id) ==
        "up:150,55@350,55:b=0,bs=0,cap=true|right:1");
}

TEST_CASE("Pointer capture: ref API early release and cleanup when capturing node unmounts") {
  constexpr const char* kRefCaptureBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, append, insert, cond } from "cppsh:rt";

const mounted = signal(true);
const handleRef = signal(null);
const state = signal("init");
const fallbackMoves = signal(0);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300 });
  prop(root, "onPress", () => mounted.set(false));
  prop(root, "onPointerMove", () => fallbackMoves.update((n) => n + 1));

  const txt = element("text");
  insert(txt, () => `${state()}|fb:${fallbackMoves()}`);
  append(root, txt);

  insert(root, cond(
    () => mounted(),
    () => {
      const box = element("view");
      prop(box, "ref", handleRef);
      prop(box, "style", { width: 100, height: 100 });
      prop(box, "onPointerDown", (e) => {
        const el = handleRef();
        el.setPointerCapture(e.pointerId);
        state.set(`captured:${el.hasPointerCapture(e.pointerId)}`);
      });
      prop(box, "onPointerMove", (e) => {
        const el = handleRef();
        if (e.clientX >= 250) {
          el.releasePointerCapture(e.pointerId);
          state.set(`released:${el.hasPointerCapture(e.pointerId)}`);
        } else {
          state.set(`drag:${e.clientX}`);
        }
      });
      return box;
    }
  ));

  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kRefCaptureBundle, "ref_capture.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId root_id = kInvalidNodeId;
  NodeId box_id = kInvalidNodeId;
  NodeId txt_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) root_id = m->id;
      if (m->mask.has(EventMask::kPointerDown)) box_id = m->id;
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "init|fb:0") txt_id = tl->id;
    }
  }
  REQUIRE(root_id != kInvalidNodeId);
  REQUIRE(box_id != kInvalidNodeId);
  REQUIRE(txt_id != kInvalidNodeId);

  // Acquire capture with custom pointerId = 7 via ref API
  PointerEvent ev;
  ev.pointer_id = 7;
  ev.client_x = 50.0f;
  ev.client_y = 50.0f;
  ev.buttons = 1;
  auto t1 = engine.dispatch_pointer_down(box_id, ev);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK(engine.core().node_plain_text(txt_id) == "captured:true|fb:0");

  // Early release during pointerMove when clientX >= 250
  ev.client_x = 260.0f;
  auto t2 = engine.dispatch_pointer_move(root_id, ev);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(engine.core().node_plain_text(txt_id) == "released:false|fb:0");

  bool saw_early_release = false;
  for (const auto& item : t2.batch.items) {
    if (auto* cap = std::get_if<MountSetPointerCapture>(&item)) {
      if (cap->id == box_id && cap->pointer_id == 7 && !cap->captured) saw_early_release = true;
    }
  }
  CHECK(saw_early_release);

  // Move on root now goes to root (fallbackMoves -> 1)
  auto t3 = engine.dispatch_pointer_move(root_id, ev);
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  CHECK(engine.core().node_plain_text(txt_id) == "released:false|fb:1");

  // Re-acquire capture, then destroy the capturing node mid-drag!
  ev.client_x = 40.0f;
  auto t4 = engine.dispatch_pointer_down(box_id, ev);
  REQUIRE_MESSAGE(t4.js.ok, t4.js.error);
  CHECK(engine.core().node_plain_text(txt_id) == "captured:true|fb:1");

  auto t5 = engine.dispatch_press(root_id);  // Unmounts box!
  REQUIRE_MESSAGE(t5.js.ok, t5.js.error);
  bool saw_destroy_release = false;
  for (const auto& item : t5.batch.items) {
    if (auto* cap = std::get_if<MountSetPointerCapture>(&item)) {
      if (cap->id == box_id && cap->pointer_id == 7 && !cap->captured) saw_destroy_release = true;
    }
  }
  CHECK(saw_destroy_release);

  // Subsequent move on root reaches root safely without touching destroyed box
  auto t6 = engine.dispatch_pointer_move(root_id, ev);
  REQUIRE_MESSAGE(t6.js.ok, t6.js.error);
  CHECK(engine.core().node_plain_text(txt_id) == "captured:true|fb:2");
}

TEST_CASE("Engine: dual-thread pointer capture, context menu, and clean shutdown") {
  constexpr const char* kDualThreadApp = R"js(
import { mount, signal } from "cppsh";
import { element, prop, append, insert } from "cppsh:rt";

const out = signal("ready");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300 });
  prop(root, "onPointerDown", (e) => {
    e.setPointerCapture();
    out.set(`pd:${e.clientX}`);
  });
  prop(root, "onPointerMove", (e) => {
    out.set(`pm:${e.clientX}`);
  });
  prop(root, "onPointerUp", (e) => {
    out.set(`pu:${e.clientX}`);
  });
  prop(root, "onContextMenu", (e) => {
    out.set(`cm:${e.x},${e.y}`);
  });
  const t = element("text");
  insert(t, () => out());
  append(root, t);
  return root;
});
)js";

  std::mutex mu;
  std::condition_variable cv;
  std::vector<MountBatch> batches;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.initial_viewport = Size{400.0f, 300.0f};
  cfg.on_mount = [&](MountBatch b) {
    {
      std::lock_guard lock(mu);
      batches.push_back(std::move(b));
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    {
      std::lock_guard lock(mu);
      errors.push_back(std::move(err));
    }
    cv.notify_all();
  };

  auto wait_for_text = [&](std::string_view expected) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, std::chrono::seconds(3), [&]() {
      for (const auto& b : batches) {
        for (const auto& item : b.items) {
          if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
            if (tl->layout && tl->layout->content.plain_text() == expected) return true;
          }
        }
      }
      return false;
    });
  };

  {
    Engine engine(std::move(cfg));
    engine.load_module(kDualThreadApp, "dual_pointer.js");
    REQUIRE(wait_for_text("ready"));

    NodeId target = kInvalidNodeId;
    {
      std::lock_guard lock(mu);
      for (const auto& b : batches) {
        for (const auto& item : b.items) {
          if (auto* m = std::get_if<MountSetEventMask>(&item)) {
            if (m->mask.has(EventMask::kPointerDown)) target = m->id;
          }
        }
      }
    }
    REQUIRE(target != kInvalidNodeId);

    PointerEvent pe;
    pe.client_x = 120.0f;
    pe.client_y = 80.0f;
    pe.buttons = 1;
    engine.dispatch_pointer_down(target, pe);
    REQUIRE(wait_for_text("pd:120"));

    // Dispatch move with kInvalidNodeId (capture-routed!) -> reaches target
    pe.client_x = 240.0f;
    engine.dispatch_pointer_move(kInvalidNodeId, pe);
    REQUIRE(wait_for_text("pm:240"));

    pe.client_x = 280.0f;
    pe.buttons = 0;
    engine.dispatch_pointer_up(kInvalidNodeId, pe);
    REQUIRE(wait_for_text("pu:280"));

    ContextMenuEvent cm;
    cm.x = 15.0f;
    cm.y = 25.0f;
    cm.client_x = 15.0f;
    cm.client_y = 25.0f;
    engine.dispatch_context_menu(target, cm);
    REQUIRE(wait_for_text("cm:15,25"));
  }

  CHECK(errors.empty());
}
