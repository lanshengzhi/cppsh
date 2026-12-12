#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using namespace cppsh;

namespace {

NodeId find_first_input(const MountBatch& batch) {
  for (const auto& item : batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item); cv && cv->kind == ViewKind::Input) {
      return cv->id;
    }
  }
  return kInvalidNodeId;
}

std::vector<NodeId> find_texts(const MountBatch& batch) {
  std::vector<NodeId> out;
  for (const auto& item : batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item); cv && cv->kind == ViewKind::Text) {
      out.push_back(cv->id);
    }
  }
  return out;
}

std::vector<NodeId> find_press_buttons(const MountBatch& batch) {
  std::vector<NodeId> out;
  for (const auto& item : batch.items) {
    if (const auto* m = std::get_if<MountSetEventMask>(&item);
        m && m->mask.has(EventMask::kPress)) {
      out.push_back(m->id);
    }
  }
  return out;
}

}  // namespace

TEST_CASE("Input onPaste: probes clipboard text/image, supports Ctrl+V & Shift+Insert, and preventDefault()") {
  ClipboardFormats formats{true, false};
  std::string clip_text = "hello\nworld";
  int probe_calls = 0;
  int read_text_calls = 0;

  DesktopServices svc;
  svc.clipboard_probe = [&](std::function<void(ClipboardFormats)> done) {
    ++probe_calls;
    done(formats);
  };
  svc.clipboard_read_text = [&](std::function<void(DesktopStringResult)> done) {
    ++read_text_calls;
    done(DesktopStringResult::ok_value(clip_text));
  };

  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, insert } from "cppsh:rt";

const draft = signal("start:");
const info = signal("none");
const shouldPrevent = signal(false);
const changes = signal(0);

mount(() => {
  const root = element("view");
  const inp = element("input");
  prop(inp, "multiline", true);
  bindProp(inp, "value", () => draft());
  prop(inp, "onChangeText", (t) => { changes.update((c) => c + 1); draft.set(t); });
  prop(inp, "onPaste", (ev) => {
    const before = ev.defaultPrevented;
    if (shouldPrevent()) ev.preventDefault();
    info.set(`${ev.hasText}:${ev.hasImage}:${ev.textLength}:${before}->${ev.defaultPrevented}`);
  });
  prop(inp, "style", { width: 260 });
  append(root, inp);

  const tInfo = element("text");
  insert(tInfo, () => `info=${info()}`);
  append(root, tInfo);

  const tVal = element("text");
  insert(tVal, () => `val=${draft()}|changes=${changes()}`);
  append(root, tVal);

  const btnToggle = element("view");
  prop(btnToggle, "onPress", () => shouldPrevent.update((v) => !v));
  append(root, btnToggle);

  return root;
});
)js";

  HeadlessEngine::Options opts;
  opts.desktop_services = std::move(svc);
  opts.text_engine = std::make_shared<linux_platform::PangoTextEngine>();
  opts.initial_viewport = Size{320.0f, 240.0f};
  HeadlessEngine engine(std::move(opts));

  auto init = engine.load_module(kBundle, "paste.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId input_id = find_first_input(init.batch);
  auto texts = find_texts(init.batch);
  auto buttons = find_press_buttons(init.batch);
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(texts.size() == 2);
  REQUIRE(buttons.size() == 1);
  CHECK(engine.core().input_has_on_paste(input_id));

  bool saw_paste_mask = false;
  bool saw_input_props = false;
  for (const auto& item : init.batch.items) {
    if (const auto* m = std::get_if<MountSetEventMask>(&item); m && m->id == input_id) {
      saw_paste_mask = m->mask.has(EventMask::kPaste);
    }
    if (const auto* ip = std::get_if<MountSetInputProps>(&item); ip && ip->id == input_id) {
      saw_input_props = ip->props.has_on_paste;
    }
  }
  CHECK(saw_paste_mask);
  CHECK(saw_input_props);

  // 1. Default Ctrl+V inserts clipboard text (multiline preserves newline).
  KeyEvent ctrl_v;
  ctrl_v.key = "v";
  ctrl_v.ctrl = true;
  auto t1 = engine.dispatch_key_down(input_id, ctrl_v);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK_FALSE(t1.default_prevented);
  CHECK(probe_calls == 1);
  CHECK(read_text_calls == 1);
  CHECK(engine.core().node_plain_text(texts[0]) == "info=true:false:11:false->false");
  CHECK(engine.core().node_plain_text(texts[1]) == "val=start:hello\nworld|changes=1");

  // 2. Enable preventDefault() and paste via Shift+Insert -> event fires, text NOT inserted.
  REQUIRE(engine.dispatch_press(buttons[0]).js.ok);
  clip_text = "blocked-paste";
  formats = ClipboardFormats{true, true};
  KeyEvent shift_ins;
  shift_ins.key = "Insert";
  shift_ins.shift = true;
  auto t2 = engine.dispatch_key_down(input_id, shift_ins);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(t2.default_prevented);
  CHECK(probe_calls == 2);
  CHECK(read_text_calls == 2);
  CHECK(engine.core().node_plain_text(texts[0]) == "info=true:true:13:false->true");
  CHECK(engine.core().node_plain_text(texts[1]) == "val=start:hello\nworld|changes=1");

  // 3. Image-only clipboard with preventDefault() off: reports hasText=false, skips text read.
  REQUIRE(engine.dispatch_press(buttons[0]).js.ok);
  formats = ClipboardFormats{false, true};
  auto t3 = engine.dispatch_key_down(input_id, ctrl_v);
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  CHECK(probe_calls == 3);
  CHECK(read_text_calls == 2);  // not called when has_text is false
  CHECK(engine.core().node_plain_text(texts[0]) == "info=false:true:0:false->false");
  CHECK(engine.core().node_plain_text(texts[1]) == "val=start:hello\nworld|changes=1");
}

TEST_CASE("Input onPaste: works with per-Engine fallback clipboard (text + image) without DesktopServices") {
  constexpr const char* kBundle = R"js(
import { mount, signal, Clipboard } from "cppsh";
import { element, prop, append, insert } from "cppsh:rt";

const draft = signal("");
const info = signal("none");

async function seed() {
  await Clipboard.writeText("abc");
  await Clipboard.writeImage(new Uint8Array([1, 2, 3]));
}

mount(() => {
  const root = element("view");
  const inp = element("input");
  prop(inp, "onChangeText", (t) => draft.set(t));
  prop(inp, "onPaste", (ev) => {
    info.set(`${ev.hasText}:${ev.hasImage}:${ev.textLength}`);
    if (ev.hasImage) ev.preventDefault();
  });
  append(root, inp);

  const t = element("text");
  insert(t, () => `${info()}|${draft()}`);
  append(root, t);

  const btn = element("view");
  prop(btn, "onPress", () => { void seed(); });
  append(root, btn);

  return root;
});
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kBundle, "paste_fallback.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  NodeId input_id = find_first_input(init.batch);
  auto texts = find_texts(init.batch);
  auto buttons = find_press_buttons(init.batch);
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(texts.size() == 1);
  REQUIRE(buttons.size() == 1);

  REQUIRE(engine.dispatch_press(buttons[0]).js.ok);
  KeyEvent ctrl_v;
  ctrl_v.key = "v";
  ctrl_v.ctrl = true;
  auto turn = engine.dispatch_key_down(input_id, ctrl_v);
  REQUIRE_MESSAGE(turn.js.ok, turn.js.error);
  CHECK(engine.core().node_plain_text(texts[0]) == "true:true:3|");
}

TEST_CASE("Input onPaste: exceptions are reported and skip default text insertion") {
  HeadlessEngine engine;
  engine.set_clipboard_text("danger");
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, append, insert } from "cppsh:rt";
const val = signal("");
mount(() => {
  const root = element("view");
  const inp = element("input");
  prop(inp, "onChangeText", (t) => val.set(t));
  prop(inp, "onPaste", () => { throw new Error("paste-boom"); });
  append(root, inp);
  const t = element("text");
  insert(t, () => val());
  append(root, t);
  return root;
});
)js";
  auto init = engine.load_module(kBundle, "paste_throw.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  NodeId input_id = find_first_input(init.batch);
  REQUIRE(input_id != kInvalidNodeId);

  KeyEvent ctrl_v;
  ctrl_v.key = "v";
  ctrl_v.ctrl = true;
  auto turn = engine.dispatch_key_down(input_id, ctrl_v);
  CHECK_FALSE(turn.js.ok);
  CHECK(turn.js.error.find("paste-boom") != std::string::npos);
  CHECK(engine.core().input_text(input_id) == "");
}

TEST_CASE("Window x/y/onBoundsChange: props propagate and bounds events update JS reactively") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, bindProp, append, insert, component, cond } from "cppsh:rt";

const posX = signal(120);
const posY = signal(240);
const boundsText = signal("none");
const showAux = signal(true);

mount(() => {
  const root = element("view");
  const t = element("text");
  insert(t, () => boundsText());
  append(root, t);

  const btnMove = element("view");
  prop(btnMove, "onPress", () => { posX.set(300); posY.set(350); });
  append(root, btnMove);

  const btnAux = element("view");
  prop(btnAux, "onPress", () => showAux.set(false));
  append(root, btnAux);

  insert(root, cond(() => showAux(), () => component(Window, {
    id: "aux",
    title: "Aux",
    width: 400,
    height: 300,
    x: 50,
    y: 60,
    onBoundsChange: (b) => boundsText.set(`aux:${b.width}x${b.height}`),
  }), () => null));

  return component(Window, {
    id: "main",
    title: "Main",
    width: 900,
    height: 700,
    get x() { return posX(); },
    get y() { return posY(); },
    onBoundsChange: (b) => boundsText.set(`${b.width}x${b.height}:${b.maximized}:${b.fullscreen}`),
    children: root,
  });
});
)js";

  HeadlessEngine engine(nullptr, Size{900.0f, 700.0f});
  auto init = engine.load_module(kBundle, "window_bounds.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId main_win = kInvalidNodeId;
  NodeId aux_win = kInvalidNodeId;
  NodeId text_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* wp = std::get_if<MountSetWindowProps>(&item)) {
      if (wp->props.id == "main") {
        main_win = wp->id;
        CHECK(wp->props.width == doctest::Approx(900.0f));
        CHECK(wp->props.height == doctest::Approx(700.0f));
        REQUIRE(wp->props.x.has_value());
        REQUIRE(wp->props.y.has_value());
        CHECK(*wp->props.x == doctest::Approx(120.0f));
        CHECK(*wp->props.y == doctest::Approx(240.0f));
        CHECK(wp->props.has_on_bounds_change);
      } else if (wp->props.id == "aux") {
        aux_win = wp->id;
        CHECK(wp->props.has_on_bounds_change);
      }
    }
    if (const auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kBoundsChange) && m->id == main_win) {
        CHECK(m->mask.has(EventMask::kBoundsChange));
      }
    }
    if (const auto* cv = std::get_if<MountCreateView>(&item); cv && cv->kind == ViewKind::Text) {
      text_id = cv->id;
    }
  }
  REQUIRE(main_win != kInvalidNodeId);
  REQUIRE(aux_win != kInvalidNodeId);
  REQUIRE(text_id != kInvalidNodeId);

  auto buttons = find_press_buttons(init.batch);
  REQUIRE(buttons.size() == 2);

  // 1. Primary window bounds change -> JS callback updates text.
  auto t1 = engine.dispatch_window_bounds_change(main_win, WindowBounds{1440.0f, 900.0f, true, false});
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK(engine.core().node_plain_text(text_id) == "1440x900:true:false");

  // 2. Secondary window bounds change -> JS callback updates text.
  auto t2 = engine.dispatch_window_bounds_change(aux_win, WindowBounds{640.0f, 480.0f, false, false});
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(engine.core().node_plain_text(text_id) == "aux:640x480");

  // 3. Reactive x/y updates propagate via MountSetWindowProps.
  auto t3 = engine.dispatch_press(buttons[0]);
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  bool saw_new_pos = false;
  for (const auto& item : t3.batch.items) {
    if (const auto* wp = std::get_if<MountSetWindowProps>(&item); wp && wp->id == main_win) {
      saw_new_pos = wp->props.x == 300.0f && wp->props.y == 350.0f;
    }
  }
  CHECK(saw_new_pos);

  // 4. Unmounting secondary window releases its onBoundsChange handler.
  auto t4 = engine.dispatch_press(buttons[1]);
  REQUIRE_MESSAGE(t4.js.ok, t4.js.error);
  CHECK_FALSE(engine.core().node_exists(aux_win));
  auto t5 = engine.dispatch_window_bounds_change(aux_win, WindowBounds{1.0f, 1.0f, false, false});
  REQUIRE_MESSAGE(t5.js.ok, t5.js.error);
  CHECK(engine.core().node_plain_text(text_id) == "aux:640x480");
}

TEST_CASE("Engine dual-thread: coalesced dispatch_window_bounds_change delivers to JS") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, insert, component } from "cppsh:rt";
const size = signal("0x0");
mount(() => component(Window, {
  id: "main",
  onBoundsChange: (b) => size.set(`${b.width}x${b.height}`),
  children: () => {
    const t = element("text");
    insert(t, () => size());
    return t;
  },
}));
)js";

  std::mutex mu;
  std::condition_variable cv;
  NodeId win_id = kInvalidNodeId;
  std::string latest;
  bool mounted = false;

  Engine::Config cfg;
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
  cfg.on_mount = [&](MountBatch batch) {
    std::lock_guard lock(mu);
    for (const auto& item : batch.items) {
      if (const auto* wp = std::get_if<MountSetWindowProps>(&item)) win_id = wp->id;
      if (const auto* tl = std::get_if<MountSetTextLayout>(&item); tl && tl->layout) {
        latest = tl->layout->content.plain_text();
        if (latest == "0x0") mounted = true;
      }
    }
    cv.notify_all();
  };

  Engine engine(std::move(cfg));
  engine.load_module(kBundle, "dual_win.js");
  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return mounted && win_id != kInvalidNodeId; }));
  }

  engine.dispatch_window_bounds_change(win_id, WindowBounds{800.0f, 600.0f, false, false});
  engine.dispatch_window_bounds_change(win_id, WindowBounds{1024.0f, 768.0f, false, false});
  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return latest == "1024x768"; }));
  }
  engine.stop();
}
