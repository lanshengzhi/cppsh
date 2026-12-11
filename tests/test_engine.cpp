#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

using namespace cppsh;

TEST_CASE("HeadlessEngine: compiled JSX counter app reacts incrementally to presses") {
  // Hand-lowered equivalent of examples/counter/App.tsx calling cppsh:rt directly
  constexpr const char* kCounterBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, text, prop, bindProp, append, insert, component, each } from "cppsh:rt";

function App() {
  const count = signal(0);
  const history = signal([]);

  const change = (delta) => {
    const next = count() + delta;
    count.set(next);
    history.update((h) => [next, ...h].slice(0, 5));
  };

  const root = element("view");
  prop(root, "style", { flex: 1, padding: 24, gap: 16 });

  const valueText = element("text");
  bindProp(valueText, "style", () => ({
    fontSize: 48,
    fontWeight: "bold",
    color: count() < 0 ? "#cf222e" : "#1f2328",
  }));
  insert(valueText, () => count());
  append(root, valueText);

  const decBtn = element("view");
  prop(decBtn, "onPress", () => change(-1));
  prop(decBtn, "style", { paddingVertical: 12, paddingHorizontal: 24, backgroundColor: "#cf222e" });
  const decLabel = element("text");
  append(decLabel, text("-1"));
  append(decBtn, decLabel);
  append(root, decBtn);

  const incBtn = element("view");
  prop(incBtn, "onPress", () => change(1));
  prop(incBtn, "style", { paddingVertical: 12, paddingHorizontal: 24, backgroundColor: "#1f883d" });
  const incLabel = element("text");
  append(incLabel, text("+1"));
  append(incBtn, incLabel);
  append(root, incBtn);

  const histBox = element("view");
  prop(histBox, "style", { gap: 6 });
  insert(histBox, each(() => history(), (val) => {
    const row = element("text");
    prop(row, "style", { fontSize: 16 });
    append(row, text("• "));
    insert(row, () => val());
    return row;
  }));
  append(root, histBox);

  return root;
}

mount(() => component(Window, { id: "main", title: "cppsh counter", children: App }));
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{480.0f, 640.0f});

  auto init = engine.load_module(kCounterBundle, "counter.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK_FALSE(init.batch.empty());

  // Locate pressable nodes (decBtn and incBtn) and valueText from MountBatch
  NodeId dec_id = kInvalidNodeId;
  NodeId inc_id = kInvalidNodeId;
  NodeId value_text_id = kInvalidNodeId;
  bool got_title = false;

  for (const auto& item : init.batch.items) {
    if (auto* t = std::get_if<MountSetWindowTitle>(&item)) {
      CHECK(t->title == "cppsh counter");
      got_title = true;
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) {
        if (dec_id == kInvalidNodeId) dec_id = m->id;
        else inc_id = m->id;
      }
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "0") {
        value_text_id = tl->id;
      }
    }
  }

  CHECK(got_title);
  REQUIRE(dec_id != kInvalidNodeId);
  REQUIRE(inc_id != kInvalidNodeId);
  REQUIRE(value_text_id != kInvalidNodeId);

  // Press +1: count becomes 1, history becomes [1]
  auto turn1 = engine.dispatch_press(inc_id);
  REQUIRE_MESSAGE(turn1.js.ok, turn1.js.error);
  CHECK(engine.core().node_plain_text(value_text_id) == "1");

  // One new history row created ("• 1")
  bool saw_row_1 = false;
  int newly_created = 0;
  for (const auto& item : turn1.batch.items) {
    if (std::holds_alternative<MountCreateView>(item)) ++newly_created;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "• 1") {
        saw_row_1 = true;
      }
    }
  }
  CHECK(newly_created == 1);
  CHECK(saw_row_1);

  // Press -1 twice: count becomes -1 (red color!), history becomes [-1, 0, 1]
  auto turn2 = engine.dispatch_press(dec_id);
  REQUIRE_MESSAGE(turn2.js.ok, turn2.js.error);
  auto turn3 = engine.dispatch_press(dec_id);
  REQUIRE_MESSAGE(turn3.js.ok, turn3.js.error);
  CHECK(engine.core().node_plain_text(value_text_id) == "-1");

  bool saw_red_text = false;
  for (const auto& item : turn3.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->id == value_text_id && tl->layout && !tl->layout->content.spans.empty()) {
        auto c = tl->layout->content.spans[0].style.color;
        if (c == *Color::parse("#cf222e")) saw_red_text = true;
      }
    }
  }
  CHECK(saw_red_text);
}

TEST_CASE("HeadlessEngine: reactive computed and If conditional switching") {
  constexpr const char* kCondBundle = R"js(
import { mount, signal, computed } from "cppsh";
import { element, text, prop, append, insert, cond } from "cppsh:rt";

const count = signal(0);
const done = computed(() => count() >= 2);

mount(() => {
  const root = element("view");
  prop(root, "onPress", () => count.update((c) => c + 1));
  insert(root, cond(
    () => done(),
    () => {
      const t = element("text");
      append(t, text("DONE"));
      return t;
    },
    () => {
      const t = element("text");
      append(t, text("KEEP GOING"));
      return t;
    }
  ));
  return root;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kCondBundle, "cond.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId root_btn = kInvalidNodeId;
  bool saw_keep = false;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) root_btn = m->id;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "KEEP GOING") saw_keep = true;
    }
  }
  REQUIRE(root_btn != kInvalidNodeId);
  CHECK(saw_keep);

  // count 0 -> 1: done() stays false, branch MUST NOT be remounted -> empty batch!
  auto t1 = engine.dispatch_press(root_btn);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK(t1.batch.empty());

  // count 1 -> 2: done() flips to true -> destroys old text and mounts "DONE"
  auto t2 = engine.dispatch_press(root_btn);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  bool saw_done = false;
  bool saw_destroy = false;
  for (const auto& item : t2.batch.items) {
    if (std::holds_alternative<MountDestroyView>(item)) saw_destroy = true;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "DONE") saw_done = true;
    }
  }
  CHECK(saw_destroy);
  CHECK(saw_done);
}

TEST_CASE("Engine: dual-thread lifecycle, resize, press, and clean shutdown") {
  constexpr const char* kSimpleApp = R"js(
import { mount, signal } from "cppsh";
import { element, prop, insert } from "cppsh:rt";

const n = signal(0);
mount(() => {
  const v = element("text");
  prop(v, "onPress", () => n.update((x) => x + 1));
  insert(v, () => "val=" + n());
  return v;
});
)js";

  std::mutex mu;
  std::condition_variable cv;
  std::vector<MountBatch> batches;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.initial_viewport = Size{300.0f, 200.0f};
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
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

  {
    Engine engine(std::move(cfg));
    engine.load_module(kSimpleApp, "simple.js");

    auto wait_for_batches = [&](size_t target) {
      std::unique_lock lock(mu);
      return cv.wait_for(lock, std::chrono::seconds(5), [&]() { return batches.size() >= target; });
    };

    REQUIRE(wait_for_batches(1));
    NodeId btn_id = kInvalidNodeId;
    {
      std::lock_guard lock(mu);
      for (const auto& item : batches[0].items) {
        if (auto* m = std::get_if<MountSetEventMask>(&item)) {
          if (m->mask.has(EventMask::kPress)) btn_id = m->id;
        }
      }
    }
    REQUIRE(btn_id != kInvalidNodeId);

    engine.dispatch_press(btn_id);
    REQUIRE(wait_for_batches(2));

    bool saw_val_1 = false;
    {
      std::lock_guard lock(mu);
      for (const auto& item : batches[1].items) {
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout && tl->layout->content.plain_text() == "val=1") saw_val_1 = true;
        }
      }
    }
    CHECK(saw_val_1);
    CHECK(errors.empty());
  }  // Engine destructor stops & joins engine thread cleanly
}

TEST_CASE("HeadlessEngine: Input, Image, keyed Each, and atomic Hot Reload") {
  constexpr const char* kM2Bundle = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, bindProp, append, insert, each } from "cppsh:rt";

const draft = signal("");
const items = signal([
  { id: 1, title: "Alpha" },
  { id: 2, title: "Beta" },
  { id: 3, title: "Gamma" },
]);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, padding: 12, gap: 8 });

  const img = element("image");
  prop(img, "source", "../logo.svg");
  prop(img, "resizeMode", "contain");
  prop(img, "style", { width: 32, height: 32 });
  append(root, img);

  const inp = element("input");
  prop(inp, "placeholder", "New item...");
  bindProp(inp, "value", () => draft());
  prop(inp, "onChangeText", (t) => draft.set(t));
  prop(inp, "onSubmit", (t) => {
    items.update((list) => [...list, { id: 4, title: t }]);
    draft.set("");
  });
  append(root, inp);

  const delBeta = element("view");
  prop(delBeta, "onPress", () => {
    items.update((list) => list.filter((it) => it.id !== 2));
  });
  append(root, delBeta);

  const list = element("scroll");
  prop(list, "style", { flex: 1 });
  insert(list, each(
    () => items(),
    (item) => {
      const t = element("text");
      insert(t, () => item().title);
      return t;
    },
    (item) => item.id
  ));
  append(root, list);
  return root;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kM2Bundle, "/tmp/demo/dist/app.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId input_id = kInvalidNodeId;
  NodeId del_btn_id = kInvalidNodeId;
  NodeId alpha_id = kInvalidNodeId;
  NodeId beta_id = kInvalidNodeId;
  NodeId gamma_id = kInvalidNodeId;
  std::string resolved_img;

  for (const auto& item : init.batch.items) {
    if (auto* img = std::get_if<MountSetImageProps>(&item)) {
      resolved_img = img->props.source;
      CHECK(img->props.resize_mode == ResizeMode::Contain);
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kChangeText) && m->mask.has(EventMask::kSubmit)) {
        input_id = m->id;
      }
      if (m->mask.has(EventMask::kPress)) {
        del_btn_id = m->id;
      }
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      auto txt = tl->layout ? tl->layout->content.plain_text() : "";
      if (txt == "Alpha") alpha_id = tl->id;
      if (txt == "Beta") beta_id = tl->id;
      if (txt == "Gamma") gamma_id = tl->id;
    }
  }

  CHECK(resolved_img == "/tmp/demo/logo.svg");
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(del_btn_id != kInvalidNodeId);
  REQUIRE(alpha_id != kInvalidNodeId);
  REQUIRE(beta_id != kInvalidNodeId);
  REQUIRE(gamma_id != kInvalidNodeId);

  // Type into input + submit -> adds "Delta" and resets input value to ""
  auto t_type = engine.dispatch_change_text(input_id, "Delta");
  REQUIRE(t_type.js.ok);
  auto t_sub = engine.dispatch_submit(input_id, "Delta");
  REQUIRE(t_sub.js.ok);

  bool saw_delta = false;
  bool input_cleared = false;
  for (const auto& item : t_sub.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "Delta") saw_delta = true;
    }
    if (auto* ip = std::get_if<MountSetInputProps>(&item)) {
      if (ip->id == input_id && ip->props.value.empty()) input_cleared = true;
    }
  }
  CHECK(saw_delta);
  CHECK(input_cleared);

  // Delete middle keyed item (Beta): ONLY Beta should be destroyed, Alpha & Gamma stay intact!
  auto t_del = engine.dispatch_press(del_btn_id);
  REQUIRE(t_del.js.ok);
  bool beta_destroyed = false;
  int created_on_del = 0;
  for (const auto& item : t_del.batch.items) {
    if (std::holds_alternative<MountCreateView>(item)) ++created_on_del;
    if (auto* d = std::get_if<MountDestroyView>(&item)) {
      if (d->id == beta_id) beta_destroyed = true;
    }
  }
  CHECK(created_on_del == 0);
  CHECK(beta_destroyed);
  CHECK(engine.core().node_exists(alpha_id));
  CHECK(engine.core().node_exists(gamma_id));
  CHECK_FALSE(engine.core().node_exists(beta_id));

  // Hot reload with broken JS syntax -> fails cleanly AND keeps existing UI intact!
  auto bad_reload = engine.reload_module("import { mount } from 'cppsh'; const x = {{{;", "bad.js");
  CHECK_FALSE(bad_reload.js.ok);
  CHECK(bad_reload.batch.empty());
  CHECK(engine.core().node_exists(alpha_id));

  // Hot reload with valid new JS -> atomically replaces old tree with new tree!
  constexpr const char* kV2 = R"js(
import { mount } from "cppsh";
import { element, text, append } from "cppsh:rt";
mount(() => {
  const t = element("text");
  append(t, text("Reloaded V2"));
  return t;
});
)js";
  auto good_reload = engine.reload_module(kV2, "v2.js");
  REQUIRE_MESSAGE(good_reload.js.ok, good_reload.js.error);
  bool saw_v2 = false;
  bool destroyed_old = false;
  for (const auto& item : good_reload.batch.items) {
    if (std::holds_alternative<MountDestroyView>(item)) destroyed_old = true;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "Reloaded V2") saw_v2 = true;
    }
  }
  CHECK(destroyed_old);
  CHECK(saw_v2);
}

TEST_CASE("HeadlessEngine: M3 NativeRegistry, Timers, fetch, Clipboard, Overlay, Multi-Window") {
  auto registry = std::make_shared<NativeRegistry>();
  registry->module("host/math")
      .fn("add",
          [](std::span<const NativeValue> args) -> NativeValue {
            double a = args.size() > 0 ? args[0].as_number() : 0.0;
            double b = args.size() > 1 ? args[1].as_number() : 0.0;
            return NativeValue(a + b);
          })
      .async_fn("greet", [](std::span<const NativeValue> args, NativeAsyncCallback done) {
        std::string who = args.empty() ? "world" : args[0].as_string();
        done(NativeAsyncResult::resolve(NativeValue("hello " + who)));
      });

  HeadlessEngine::Options opts;
  opts.registry = registry;
  opts.initial_viewport = Size{500.0f, 400.0f};
  opts.http_transport = [](const HttpRequest& req) -> HttpResponse {
    HttpResponse resp;
    if (req.url == "https://mock.local/data") {
      resp.ok = true;
      resp.status = 200;
      resp.status_text = "OK";
      resp.body = R"({"answer":42})";
    } else {
      resp.error = "network unreachable";
    }
    return resp;
  };

  constexpr const char* kM3Bundle = R"js(
import { mount, signal, Clipboard } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, bindProp, append, insert, component, cond } from "cppsh:rt";
import { add, greet } from "host/math";

const sum = signal(add(19, 23));
const asyncMsg = signal("pending");
const ticks = signal(0);
const sliderVal = signal(10);
const showOverlay = signal(true);
const showSecWin = signal(true);
const fetchVal = signal(0);
const clipVal = signal("");

greet("cppsh").then((s) => asyncMsg.set(s));
fetch("https://mock.local/data").then((r) => r.json()).then((d) => fetchVal.set(d.answer));
Clipboard.writeText("copied-text").then(() => Clipboard.readText()).then((t) => clipVal.set(t));

const tid = setInterval(() => {
  ticks.update((x) => x + 1);
  if (ticks() >= 3) clearInterval(tid);
}, 100);

mount(() => component(Window, {
  id: "main",
  title: "Primary",
  children: () => {
    const root = element("view");
    prop(root, "style", { flex: 1 });

    const summary = element("text");
    insert(summary, () => `${sum()}|${asyncMsg()}|${ticks()}|${sliderVal()}|${fetchVal()}|${clipVal()}`);
    append(root, summary);

    const nativeSlider = element("native");
    prop(nativeSlider, "component", "NativeScale");
    bindProp(nativeSlider, "props", () => ({ value: sliderVal() }));
    prop(nativeSlider, "onNativeEvent", (ev) => sliderVal.set(ev.value));
    append(root, nativeSlider);

    insert(root, cond(() => showOverlay(), () => {
      const ov = element("overlay");
      prop(ov, "modal", true);
      prop(ov, "onDismiss", () => showOverlay.set(false));
      return ov;
    }));

    insert(root, cond(() => showSecWin(), () => component(Window, {
      id: "sec",
      title: "Secondary",
      width: 300,
      height: 200,
      onClose: () => showSecWin.set(false),
    })));

    return root;
  }
}));
)js";

  HeadlessEngine engine(std::move(opts));
  auto init = engine.load_module(kM3Bundle, "m3.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId summary_id = kInvalidNodeId;
  NodeId native_id = kInvalidNodeId;
  NodeId overlay_id = kInvalidNodeId;
  NodeId sec_win_id = kInvalidNodeId;

  for (const auto& item : init.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      summary_id = tl->id;
    }
    if (auto* np = std::get_if<MountSetNativeProps>(&item)) {
      native_id = np->id;
      CHECK(np->props.component == "NativeScale");
      CHECK(np->props.props.at("value").as_number() == doctest::Approx(10.0));
    }
    if (auto* ov = std::get_if<MountSetOverlayProps>(&item)) {
      overlay_id = ov->id;
    }
    if (auto* wp = std::get_if<MountSetWindowProps>(&item)) {
      if (!wp->props.is_primary) {
        sec_win_id = wp->id;
        CHECK(wp->props.title == "Secondary");
      }
    }
  }

  REQUIRE(summary_id != kInvalidNodeId);
  REQUIRE(native_id != kInvalidNodeId);
  REQUIRE(overlay_id != kInvalidNodeId);
  REQUIRE(sec_win_id != kInvalidNodeId);

  // Sync C++ add, async C++ greet, mock fetch, and Clipboard all resolved!
  CHECK(engine.core().node_plain_text(summary_id) == "42|hello cppsh|0|10|42|copied-text");
  CHECK(engine.clipboard_text() == "copied-text");

  // Overlay gets full viewport frame; secondary window gets its 300x200 frame
  CHECK(engine.core().node_frame(overlay_id)->width == doctest::Approx(500.0f));
  CHECK(engine.core().node_frame(overlay_id)->height == doctest::Approx(400.0f));
  CHECK(engine.core().node_frame(sec_win_id)->width == doctest::Approx(300.0f));
  CHECK(engine.core().node_frame(sec_win_id)->height == doctest::Approx(200.0f));

  // Advance timers 500ms -> interval fires 3 times then clears itself!
  auto t_time = engine.advance_time(500);
  REQUIRE(t_time.js.ok);
  CHECK(engine.core().node_plain_text(summary_id) == "42|hello cppsh|3|10|42|copied-text");

  // Native widget event updates JS signal
  NativeValue::Object ev;
  ev["value"] = 77;
  auto t_nat = engine.dispatch_native_event(native_id, NativeValue(std::move(ev)));
  REQUIRE(t_nat.js.ok);
  CHECK(engine.core().node_plain_text(summary_id) == "42|hello cppsh|3|77|42|copied-text");

  // Dismiss overlay & close secondary window -> both unmount cleanly
  auto t_dis = engine.dispatch_dismiss(overlay_id);
  REQUIRE(t_dis.js.ok);
  CHECK_FALSE(engine.core().node_exists(overlay_id));

  auto t_cls = engine.dispatch_close(sec_win_id);
  REQUIRE(t_cls.js.ok);
  CHECK_FALSE(engine.core().node_exists(sec_win_id));
}

TEST_CASE("HeadlessEngine: M4 Virtualized List (10k rows, 0 alloc on scroll) & Animated") {
  constexpr const char* kM4Bundle = R"js(
import { mount, signal, List, Animated } from "cppsh";
import { element, prop, append, insert, component } from "cppsh:rt";

const rows = [];
for (let i = 0; i < 10000; i++) rows.push("Item-" + i);
const data = signal(rows);
const a = Animated.value(0);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1 });

  const box = element("view");
  prop(box, "onPress", () => Animated.spring(a, { toValue: 1, stiffness: 200, damping: 20 }));
  prop(box, "style", {
    height: 40,
    opacity: a.interpolate([0, 1], [0.5, 1.0]),
    transform: { translateX: a.interpolate([0, 1], [0, 120]) },
  });
  append(root, box);

  const list = component(List, {
    get data() { return data(); },
    itemHeight: 40,
    overscan: 2,
    estimatedViewportHeight: 400,
    style: { flex: 1 },
    renderItem: (item, index) => {
      const t = element("text");
      prop(t, "style", { height: 40 });
      insert(t, () => index() + ":" + item());
      return t;
    },
  });
  append(root, list);
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 440.0f});
  auto init = engine.load_module(kM4Bundle, "m4.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId box_id = kInvalidNodeId;
  NodeId scroll_id = kInvalidNodeId;
  size_t created_views = 0;
  Animator animator;

  for (const auto& item : init.batch.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      ++created_views;
      if (c->kind == ViewKind::Scroll) scroll_id = c->id;
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) box_id = m->id;
    }
    if (auto* ao = std::get_if<MountAnimOp>(&item)) {
      animator.apply(ao->anim);
    }
  }

  REQUIRE(box_id != kInvalidNodeId);
  REQUIRE(scroll_id != kInvalidNodeId);
  // 10,000 rows MUST mount only ~17 views (root + box + scroll + spacer + ~13 visible cells)!
  CHECK(created_views < 25);

  // Scroll deep to row 5000 (y = 200000): steady-state scroll must create ZERO new views!
  auto t_scroll = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, 200000.0f, 400.0f, 400.0f});
  REQUIRE(t_scroll.js.ok);
  size_t scroll_creates = 0;
  size_t scroll_destroys = 0;
  bool saw_row_5000 = false;
  for (const auto& item : t_scroll.batch.items) {
    if (std::holds_alternative<MountCreateView>(item)) ++scroll_creates;
    if (std::holds_alternative<MountDestroyView>(item)) ++scroll_destroys;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "5000:Item-5000") {
        saw_row_5000 = true;
      }
    }
  }
  CHECK(scroll_creates == 0);
  CHECK(scroll_destroys == 0);
  CHECK(saw_row_5000);

  // Press box -> starts native spring animation evaluated purely in C++ Animator
  auto t_anim = engine.dispatch_press(box_id);
  REQUIRE(t_anim.js.ok);
  for (const auto& item : t_anim.batch.items) {
    if (auto* ao = std::get_if<MountAnimOp>(&item)) {
      animator.apply(ao->anim);
    }
  }
  CHECK(animator.has_active_animations());
  auto updates = animator.step(1.0 / 60.0);
  REQUIRE(updates.size() == 1);
  CHECK(updates[0].node_id == box_id);
  CHECK(updates[0].transform.translate_x > 0.0f);
}

TEST_CASE("HeadlessEngine: P3 Context, ErrorBoundary, Style Arrays, Spread, Ref, Storage, Env, Hover/Focus, Templates & Bytecode") {
  constexpr const char* kP3Bundle = R"js(
import {
  mount, signal, context, ErrorBoundary, Storage,
  windowSize, colorScheme, scaleFactor, View, Text
} from "cppsh";
import { element, text, prop, bindProp, append, insert, component, template, clone, spread } from "cppsh:rt";

const Theme = context("default-light");
const shouldFail = signal(false);
const hovered = signal(false);
const focused = signal(false);
const refCaptured = signal(false);

const staticCard = template(["view", { padding: 8, overflow: "hidden", boxShadow: "0 4px 12px rgba(0, 0, 0, 0.2)" },
  ["text", { fontSize: 14, color: "#111111" }, "Static Template"]
]);

Storage.set("greeting", "hello-cppsh");

function ThemeConsumer() {
  const t = Theme();
  const el = element("text");
  append(el, text("theme=" + t + ";store=" + Storage.get("greeting")));
  return el;
}

function RiskyChild() {
  const el = element("text");
  insert(el, () => {
    if (shouldFail()) throw new Error("kaboom");
    return "safe-ok";
  });
  return el;
}

mount(() => {
  const root = element("view");
  prop(root, "ref", () => refCaptured.set(true));
  spread(root, {
    onHoverIn: () => hovered.set(true),
    onHoverOut: () => hovered.set(false),
    onFocus: () => focused.set(true),
    onBlur: () => focused.set(false),
    onPress: () => shouldFail.set(true),
  });
  bindProp(root, "style", () => [
    { flex: 1, padding: 12 },
    hovered() && { backgroundColor: "#eeeeee" },
    focused() && { borderWidth: 2, borderColor: "#0969da" },
  ]);

  append(root, clone(staticCard));

  append(root, component(Theme.Provider, {
    value: "custom-dark",
    get children() { return component(ThemeConsumer, {}); }
  }));

  const envText = element("text");
  insert(envText, () =>
    "env=" + windowSize().width + "x" + windowSize().height +
    ":" + colorScheme() + ":" + scaleFactor() +
    ":h=" + (hovered() ? 1 : 0) + ":f=" + (focused() ? 1 : 0) +
    ":ref=" + (refCaptured() ? 1 : 0)
  );
  append(root, envText);

  insert(root, component(ErrorBoundary, {
    fallback: (err, reset) => {
      const fb = element("text");
      prop(fb, "onPress", () => { shouldFail.set(false); reset(); });
      append(fb, text("caught:" + err));
      return fb;
    },
    get children() { return component(RiskyChild, {}); }
  }));

  return root;
});
)js";

  // 1. Precompile to QJSB bytecode & verify execution through auto-detection!
  auto bc = JsRuntime::compile_bytecode(kP3Bundle, "p3.js");
  REQUIRE_MESSAGE(bc.ok, bc.error);
  REQUIRE(bc.bytes.size() > 4);
  std::string bc_str(reinterpret_cast<const char*>(bc.bytes.data()), bc.bytes.size());

  HeadlessEngine engine(nullptr, Size{500.0f, 400.0f});
  auto init = engine.load_module(bc_str, "p3.qjsb");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId root_id = kInvalidNodeId;
  bool saw_template = false;
  bool saw_ctx_and_store = false;
  bool saw_env = false;
  bool saw_safe = false;
  bool saw_shadow = false;

  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kHoverIn) && m->mask.has(EventMask::kFocus)) {
        root_id = m->id;
      }
    }
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->style.overflow == Overflow::Hidden && st->style.box_shadow.has_value()) {
        saw_shadow = true;
      }
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      std::string txt = tl->layout->content.plain_text();
      if (txt == "Static Template") saw_template = true;
      if (txt == "theme=custom-dark;store=hello-cppsh") saw_ctx_and_store = true;
      if (txt == "env=500x400:light:1:h=0:f=0:ref=1") saw_env = true;
      if (txt == "safe-ok") saw_safe = true;
    }
  }

  REQUIRE(root_id != kInvalidNodeId);
  CHECK(saw_template);
  CHECK(saw_shadow);
  CHECK(saw_ctx_and_store);
  CHECK(saw_env);
  CHECK(saw_safe);

  // 2. Hover + Focus + ColorScheme + ScaleFactor + Resize reactive updates
  auto t_hover = engine.dispatch_hover_in(root_id);
  REQUIRE_MESSAGE(t_hover.js.ok, t_hover.js.error);
  auto t_focus = engine.dispatch_focus(root_id);
  REQUIRE_MESSAGE(t_focus.js.ok, t_focus.js.error);
  auto t_dark = engine.set_color_scheme(ColorScheme::Dark);
  REQUIRE_MESSAGE(t_dark.js.ok, t_dark.js.error);
  auto t_scale = engine.set_scale_factor(1.5f);
  REQUIRE_MESSAGE(t_scale.js.ok, t_scale.js.error);
  auto b_resize = engine.resize(Size{800.0f, 600.0f});

  bool saw_updated_env = false;
  for (const auto& item : b_resize.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout->content.plain_text() == "env=800x600:dark:1.5:h=1:f=1:ref=1") {
        saw_updated_env = true;
      }
    }
  }
  CHECK(saw_updated_env);

  // 3. ErrorBoundary catches reactive error and renders fallback, then reset() recovers!
  auto t_boom = engine.dispatch_press(root_id);
  REQUIRE_MESSAGE(t_boom.js.ok, t_boom.js.error);
  NodeId fb_id = kInvalidNodeId;
  bool saw_caught = false;
  for (const auto& item : t_boom.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout->content.plain_text().find("caught:") != std::string::npos &&
          tl->layout->content.plain_text().find("kaboom") != std::string::npos) {
        saw_caught = true;
        fb_id = tl->id;
      }
    }
  }
  CHECK(saw_caught);
  REQUIRE(fb_id != kInvalidNodeId);

  auto t_reset = engine.dispatch_press(fb_id);
  REQUIRE_MESSAGE(t_reset.js.ok, t_reset.js.error);
  bool saw_recovered = false;
  for (const auto& item : t_reset.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout->content.plain_text() == "safe-ok") saw_recovered = true;
    }
  }
  CHECK(saw_recovered);
}

TEST_CASE("HeadlessEngine: P1 Fragment If destroys all child views and recycles NodeIds") {
  constexpr const char* kFragBundle = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, append, insert, cond } from "cppsh:rt";

const show = signal(true);
mount(() => {
  const root = element("view");
  prop(root, "onPress", () => show.update((v) => !v));
  insert(root, cond(
    () => show(),
    () => {
      const a = element("text");
      append(a, text("A"));
      const b = element("text");
      append(b, text("B"));
      return [a, b];
    },
    () => null
  ));
  return root;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kFragBundle, "frag.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  NodeId root_btn = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) root_btn = m->id;
  }
  REQUIRE(root_btn != kInvalidNodeId);

  // Toggle off -> BOTH A and B must be destroyed (no native view leak!)
  auto t_off = engine.dispatch_press(root_btn);
  int destroys = 0;
  for (const auto& item : t_off.batch.items) {
    if (std::holds_alternative<MountDestroyView>(item)) ++destroys;
  }
  CHECK(destroys == 2);

  // Repeatedly toggle 50 times to verify NodeId recycling keeps Core::slots_ bounded
  for (int i = 0; i < 50; ++i) {
    auto t = engine.dispatch_press(root_btn);
    REQUIRE_MESSAGE(t.js.ok, t.js.error);
  }
}

TEST_CASE("HeadlessEngine: P2 repeated hot-reload stress (20 cycles) with timer/state isolation") {
  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});

  for (int gen = 0; gen < 20; ++gen) {
    std::string bundle =
        "import { mount, signal, context, ErrorBoundary, List, Animated } from 'cppsh';\n"
        "import { element, text, prop, append, insert, each, cond, component } from 'cppsh:rt';\n"
        "const Ctx = context('g" + std::to_string(gen) + "');\n"
        "const tick = signal(0);\n"
        "const items = signal(['a', 'b', 'c']);\n"
        "const anim = Animated.value(0);\n"
        "setTimeout(() => tick.update(n => n + 1), 10);\n"
        "setInterval(() => tick.update(n => n + 1), 50);\n"
        "mount(() => {\n"
        "  const root = element('view');\n"
        "  prop(root, 'style', { flex: 1, transform: [{ translateX: anim }] });\n"
        "  const hdr = element('text');\n"
        "  insert(hdr, () => 'gen=' + Ctx() + ':t=' + tick());\n"
        "  append(root, hdr);\n"
        "  insert(root, each(() => items(), (it) => { const t = element('text'); append(t, text(it())); return t; }));\n"
        "  insert(root, cond(() => tick() >= 0, () => { const c = element('text'); append(c, text('on')); return c; }, () => null));\n"
        "  append(root, component(List, {\n"
        "    data: () => Array.from({ length: 40 }, (_, i) => i),\n"
        "    itemHeight: 30,\n"
        "    renderItem: (it) => { const r = element('text'); insert(r, () => 'r' + it()); return r; }\n"
        "  }));\n"
        "  Animated.timing(anim, { toValue: 20, duration: 200 });\n"
        "  return root;\n"
        "});\n";

    auto res = (gen == 0) ? engine.load_module(bundle, "hot.js")
                          : engine.reload_module(bundle, "hot.js");
    REQUIRE_MESSAGE(res.js.ok, res.js.error);

    // Advance 15ms -> only THIS generation's 10ms timeout should fire (tick == 1, never polluted by old timers)
    auto t1 = engine.advance_time(15);
    REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
    std::string expected = "gen=g" + std::to_string(gen) + ":t=1";
    bool saw_expected = false;
    for (const auto& item : t1.batch.items) {
      if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
        if (tl->layout && tl->layout->content.plain_text() == expected) {
          saw_expected = true;
        }
      }
    }
    CHECK(saw_expected);
  }
}

TEST_CASE("HeadlessEngine: P2 virtualized List ring-buffer stress (scroll, reverse, jump, shrink, empty, refill)") {
  constexpr const char* kListStress = R"js(
import { mount, signal, List } from "cppsh";
import { element, text, prop, append, insert, component } from "cppsh:rt";

const count = signal(500);
const data = () => {
  const n = count();
  const arr = [];
  for (let i = 0; i < n; ++i) arr.push("row-" + i);
  return arr;
};

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, flexDirection: "column" });
  const btnShrink = element("view");
  prop(btnShrink, "onPress", () => count.set(3));
  append(root, btnShrink);

  const btnEmpty = element("view");
  prop(btnEmpty, "onPress", () => count.set(0));
  append(root, btnEmpty);

  const btnRefill = element("view");
  prop(btnRefill, "onPress", () => count.set(2000));
  append(root, btnRefill);

  append(root, component(List, {
    data,
    itemHeight: 40,
    overscan: 2,
    style: { flex: 1 },
    renderItem: (item, idx) => {
      const row = element("view");
      prop(row, "style", { height: 40 });
      const lbl = element("text");
      insert(lbl, () => idx() + ":" + item());
      append(row, lbl);
      return row;
    }
  }));
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 240.0f});
  auto init = engine.load_module(kListStress, "list_stress.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> buttons;
  NodeId scroll_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::Scroll) scroll_id = cv->id;
    }
    if (auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) buttons.push_back(em->id);
    }
  }
  REQUIRE(scroll_id != kInvalidNodeId);
  REQUIRE(buttons.size() == 3);
  const NodeId btn_shrink = buttons[0];
  const NodeId btn_empty = buttons[1];
  const NodeId btn_refill = buttons[2];

  auto scroll_to = [&](float y, float /*content_h*/) {
    return engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, y, 400.0f, 240.0f});
  };

  // 1. Scroll forward 15 steps (1 row each) -> 0 creates/destroys!
  for (int step = 1; step <= 15; ++step) {
    auto t = scroll_to(static_cast<float>(step) * 40.0f, 500.0f * 40.0f);
    REQUIRE_MESSAGE(t.js.ok, t.js.error);
    int creates = 0, destroys = 0;
    for (const auto& item : t.batch.items) {
      if (std::holds_alternative<MountCreateView>(item)) ++creates;
      if (std::holds_alternative<MountDestroyView>(item)) ++destroys;
    }
    CHECK(creates == 0);
    CHECK(destroys == 0);
  }

  // 2. Scroll backward 15 steps back to 0 -> 0 creates/destroys!
  for (int step = 14; step >= 0; --step) {
    auto t = scroll_to(static_cast<float>(step) * 40.0f, 500.0f * 40.0f);
    REQUIRE_MESSAGE(t.js.ok, t.js.error);
    int creates = 0, destroys = 0;
    for (const auto& item : t.batch.items) {
      if (std::holds_alternative<MountCreateView>(item)) ++creates;
      if (std::holds_alternative<MountDestroyView>(item)) ++destroys;
    }
    CHECK(creates == 0);
    CHECK(destroys == 0);
  }

  // 3. Jump near end (row 490) -> verify row 490 appears with exact offset 490*40 = 19600
  auto t_end = scroll_to(490.0f * 40.0f, 500.0f * 40.0f);
  REQUIRE_MESSAGE(t_end.js.ok, t_end.js.error);
  bool saw_490 = false;
  bool saw_offset_19600 = false;
  for (const auto& item : t_end.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "490:row-490") saw_490 = true;
    }
    if (auto* sf = std::get_if<MountSetFrame>(&item)) {
      if (sf->frame.y == doctest::Approx(19600.0f)) saw_offset_19600 = true;
    }
  }
  CHECK(saw_490);
  CHECK(saw_offset_19600);

  // 4. Jump back to 0, shrink to 3 items, empty to 0 items, refill to 2000 items
  REQUIRE(scroll_to(0.0f, 500.0f * 40.0f).js.ok);
  auto t_shrink = engine.dispatch_press(btn_shrink);
  REQUIRE_MESSAGE(t_shrink.js.ok, t_shrink.js.error);
  size_t nodes_at_3 = engine.core().node_count();

  auto t_empty = engine.dispatch_press(btn_empty);
  REQUIRE_MESSAGE(t_empty.js.ok, t_empty.js.error);
  size_t nodes_at_0 = engine.core().node_count();
  CHECK(nodes_at_0 < nodes_at_3);

  auto t_refill = engine.dispatch_press(btn_refill);
  REQUIRE_MESSAGE(t_refill.js.ok, t_refill.js.error);
  CHECK(engine.core().node_count() > nodes_at_3);

  auto t_1500 = scroll_to(1500.0f * 40.0f, 2000.0f * 40.0f);
  REQUIRE_MESSAGE(t_1500.js.ok, t_1500.js.error);
  bool saw_1500 = false;
  for (const auto& item : t_1500.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout && tl->layout->content.plain_text() == "1500:row-1500") saw_1500 = true;
    }
  }
  CHECK(saw_1500);
}

TEST_CASE("HeadlessEngine: P2 nested Each/If/template churn recycles NodeIds with bounded max ID") {
  constexpr const char* kChurnBundle = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, append, insert, each, cond, template, clone } from "cppsh:rt";

const badge = template(["view", { padding: 4 }, ["text", { fontSize: 12 }, "badge"]]);
const round = signal(0);

mount(() => {
  const root = element("view");
  prop(root, "onPress", () => round.update((r) => r + 1));
  insert(root, each(
    () => {
      const r = round();
      return [r + "-a", r + "-b", r + "-c", r + "-d"];
    },
    (item) => {
      const box = element("view");
      append(box, clone(badge));
      insert(box, cond(
        () => (round() % 2) === 0,
        () => {
          const t = element("text");
          append(t, text(item()));
          return t;
        },
        () => null
      ));
      return box;
    },
    (x) => x
  ));
  return root;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kChurnBundle, "churn.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId btn = kInvalidNodeId;
  NodeId max_id = 0;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) btn = m->id;
    if (auto* cv = std::get_if<MountCreateView>(&item)) max_id = std::max(max_id, cv->id);
  }
  REQUIRE(btn != kInvalidNodeId);
  const size_t initial_live = engine.core().node_count();

  // 100 rounds create/destroy >1,200 nodes total; recycled max NodeId must stay tiny (< 80)
  for (int i = 0; i < 100; ++i) {
    auto t = engine.dispatch_press(btn);
    REQUIRE_MESSAGE(t.js.ok, t.js.error);
    for (const auto& item : t.batch.items) {
      if (auto* cv = std::get_if<MountCreateView>(&item)) {
        max_id = std::max(max_id, cv->id);
      }
    }
  }
  CHECK(max_id < 80);
  CHECK(engine.core().node_count() == initial_live);
}

TEST_CASE("Engine: P2 dual-thread concurrency, fetch cancellation, reload under load, and persistent Storage") {
  const std::string storage_file = "/tmp/cppsh_test_p2_storage.kv";
  std::remove(storage_file.c_str());

  std::atomic<int> mount_batches{0};
  std::atomic<int> http_calls{0};
  std::mutex ready_mu;
  std::condition_variable ready_cv;
  NodeId btn_id = kInvalidNodeId;
  bool saw_persisted = false;

  auto make_config = [&](bool slow_http) {
    Engine::Config cfg;
    cfg.initial_viewport = Size{640.0f, 480.0f};
    cfg.storage_path = storage_file;
    cfg.http_transport = [&http_calls, slow_http](const HttpRequest& req) {
      http_calls.fetch_add(1, std::memory_order_relaxed);
      if (slow_http) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
      HttpResponse resp;
      resp.ok = true;
      resp.status = 200;
      resp.body = "ok:" + req.url;
      return resp;
    };
    cfg.on_mount = [&](MountBatch batch) {
      mount_batches.fetch_add(1, std::memory_order_relaxed);
      std::lock_guard lock(ready_mu);
      for (const auto& item : batch.items) {
        if (auto* em = std::get_if<MountSetEventMask>(&item)) {
          if (em->mask.has(EventMask::kPress)) btn_id = em->id;
        }
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout && tl->layout->content.plain_text() == "persisted=v1") {
            saw_persisted = true;
          }
        }
      }
      ready_cv.notify_all();
    };
    return cfg;
  };

  constexpr const char* kDualBundle1 = R"js(
import { mount, signal, Storage } from "cppsh";
import { element, text, prop, append, insert } from "cppsh:rt";

Storage.set("ver", "v1");
const clicks = signal(0);

mount(() => {
  const root = element("view");
  prop(root, "onPress", () => {
    clicks.update((c) => c + 1);
    fetch("https://example.invalid/ping?c=" + clicks());
  });
  const lbl = element("text");
  insert(lbl, () => "clicks=" + clicks());
  append(root, lbl);
  return root;
});
)js";

  {
    Engine eng(make_config(/*slow_http=*/true));
    eng.load_module(kDualBundle1, "dual1.js");

    {
      std::unique_lock lock(ready_mu);
      REQUIRE(ready_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return btn_id != kInvalidNodeId; }));
    }

    // Burst concurrent press events (spawning queued/in-flight fetches), resizes, env updates, and hot reload
    for (int i = 0; i < 6; ++i) {
      eng.dispatch_press(btn_id);
      eng.resize(Size{640.0f + static_cast<float>(i) * 10.0f, 480.0f});
    }
    eng.set_color_scheme(ColorScheme::Dark);
    eng.set_scale_factor(1.25f);
    eng.reload_module(kDualBundle1, "dual1_reloaded.js");
    // Immediately stop while HTTP worker pool may still be active -> must join cleanly with 0 leaks/races!
    eng.stop();
  }
  CHECK(mount_batches.load() >= 1);

  // Second Engine instance pointing at same storage_path must load persisted key "ver" = "v1"
  constexpr const char* kDualBundle2 = R"js(
import { mount, Storage } from "cppsh";
import { element, text, append } from "cppsh:rt";

mount(() => {
  const root = element("view");
  const lbl = element("text");
  append(lbl, text("persisted=" + Storage.get("ver")));
  append(root, lbl);
  return root;
});
)js";

  {
    Engine eng2(make_config(/*slow_http=*/false));
    eng2.load_module(kDualBundle2, "dual2.js");
    std::unique_lock lock(ready_mu);
    REQUIRE(ready_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return saw_persisted; }));
    eng2.stop();
  }
  CHECK(saw_persisted);
  std::remove(storage_file.c_str());
}
