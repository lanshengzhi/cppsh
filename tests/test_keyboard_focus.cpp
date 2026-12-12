#include "cppsh/engine/engine.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

using namespace cppsh;

TEST_CASE("HeadlessEngine: node-level onKeyDown and onKeyUp bubble to Window with stopPropagation and preventDefault") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, append, insert, component } from "cppsh:rt";

const log = signal("");
const inputVal = signal("");
const submitted = signal("");

function pushLog(entry) {
  log.update((prev) => (prev ? prev + "|" + entry : entry));
}

function App() {
  const outer = element("view");
  prop(outer, "onKeyDown", (ev) => {
    pushLog(`outer:down:${ev.key}:c=${ev.ctrl ? 1 : 0}:s=${ev.shift ? 1 : 0}:a=${ev.alt ? 1 : 0}:m=${ev.meta ? 1 : 0}:dp=${ev.defaultPrevented ? 1 : 0}:same=${ev.target === ev.currentTarget ? 1 : 0}`);
    if (ev.key === "StopAtOuter") {
      ev.stopPropagation();
    }
  });
  prop(outer, "onKeyUp", (ev) => {
    pushLog(`outer:up:${ev.key}`);
    if (ev.key === "StopUpAtOuter") {
      ev.stopPropagation();
    }
  });

  const inner = element("view");
  prop(inner, "style", { focusable: true });
  prop(inner, "onKeyDown", (ev) => {
    pushLog(`inner:down:${ev.key}:same=${ev.target === ev.currentTarget ? 1 : 0}`);
    if (ev.key === "PreventMe") {
      ev.preventDefault();
    }
  });
  prop(inner, "onKeyUp", (ev) => {
    pushLog(`inner:up:${ev.key}`);
  });
  append(outer, inner);

  const inp = element("input");
  prop(inp, "value", "");
  prop(inp, "onChangeText", (t) => inputVal.set(t));
  prop(inp, "onSubmit", (t) => submitted.set(t));
  prop(inp, "onKeyDown", (ev) => {
    if (ev.key === "x" || (ev.key === "Enter" && ev.ctrl)) {
      ev.preventDefault();
    }
  });
  append(outer, inp);

  const out = element("text");
  insert(out, () => log());
  append(outer, out);

  const inpStatus = element("text");
  insert(inpStatus, () => `val=${inputVal()};sub=${submitted()}`);
  append(outer, inpStatus);

  return outer;
}

mount(() => component(Window, {
  id: "main",
  title: "Keys",
  onKeyDown: (ev) => {
    pushLog(`win:down:${ev.key}:dp=${ev.defaultPrevented ? 1 : 0}`);
  },
  onKeyUp: (ev) => {
    pushLog(`win:up:${ev.key}`);
  },
  children: App,
}));
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kBundle, "keys.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId inner_id = kInvalidNodeId;
  NodeId input_id = kInvalidNodeId;
  NodeId log_text_id = kInvalidNodeId;
  NodeId inp_status_id = kInvalidNodeId;

  for (const auto& item : init.batch.items) {
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->style.focusable) inner_id = st->id;
    }
    if (auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Input) input_id = cr->id;
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->layout) {
        std::string txt = tl->layout->content.plain_text();
        if (txt.empty()) log_text_id = tl->id;
        else if (txt == "val=;sub=") inp_status_id = tl->id;
      }
    }
  }
  REQUIRE(inner_id != kInvalidNodeId);
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(log_text_id != kInvalidNodeId);
  REQUIRE(inp_status_id != kInvalidNodeId);

  // 1. KeyDown bubbles inner -> outer -> Window with modifiers and target != currentTarget on ancestors
  auto t1 = engine.dispatch_key_down(inner_id, KeyEvent{"k", true, false, true, false});
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK_FALSE(t1.default_prevented);
  CHECK(engine.core().node_plain_text(log_text_id) ==
        "inner:down:k:same=1|outer:down:k:c=1:s=0:a=1:m=0:dp=0:same=0|win:down:k:dp=0");

  // 2. KeyUp bubbles inner -> outer -> Window
  auto t2 = engine.dispatch_key_up(inner_id, KeyEvent{"k", true, false, true, false});
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(engine.core().node_plain_text(log_text_id) ==
        "inner:down:k:same=1|outer:down:k:c=1:s=0:a=1:m=0:dp=0:same=0|win:down:k:dp=0|"
        "inner:up:k|outer:up:k|win:up:k");

  // 3. stopPropagation() at outer prevents delivery to Window
  auto t3 = engine.dispatch_key_down(inner_id, KeyEvent{"StopAtOuter"});
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  CHECK_FALSE(t3.default_prevented);
  auto log3 = engine.core().node_plain_text(log_text_id).value_or("");
  CHECK(log3.find("inner:down:StopAtOuter") != std::string::npos);
  CHECK(log3.find("outer:down:StopAtOuter") != std::string::npos);
  CHECK(log3.find("win:down:StopAtOuter") == std::string::npos);

  auto t3u = engine.dispatch_key_up(inner_id, KeyEvent{"StopUpAtOuter"});
  REQUIRE_MESSAGE(t3u.js.ok, t3u.js.error);
  auto log3u = engine.core().node_plain_text(log_text_id).value_or("");
  CHECK(log3u.find("outer:up:StopUpAtOuter") != std::string::npos);
  CHECK(log3u.find("win:up:StopUpAtOuter") == std::string::npos);

  // 4. preventDefault() propagates defaultPrevented=true to ancestors and sets TurnResult.default_prevented
  auto t4 = engine.dispatch_key_down(inner_id, KeyEvent{"PreventMe"});
  REQUIRE_MESSAGE(t4.js.ok, t4.js.error);
  CHECK(t4.default_prevented);
  auto log4 = engine.core().node_plain_text(log_text_id).value_or("");
  CHECK(log4.find("outer:down:PreventMe:c=0:s=0:a=0:m=0:dp=1:same=0|win:down:PreventMe:dp=1") !=
        std::string::npos);

  // 5. Input default text insertion / submit, suppressed when preventDefault() is called
  auto ti1 = engine.dispatch_key_down(input_id, KeyEvent{"a"});
  REQUIRE_MESSAGE(ti1.js.ok, ti1.js.error);
  CHECK_FALSE(ti1.default_prevented);
  CHECK(engine.core().node_plain_text(inp_status_id) == "val=a;sub=");

  auto ti2 = engine.dispatch_key_down(input_id, KeyEvent{"x"});
  REQUIRE_MESSAGE(ti2.js.ok, ti2.js.error);
  CHECK(ti2.default_prevented);
  CHECK(engine.core().node_plain_text(inp_status_id) == "val=a;sub=");

  auto ti3 = engine.dispatch_key_down(input_id, KeyEvent{"Enter", /*ctrl=*/true});
  REQUIRE_MESSAGE(ti3.js.ok, ti3.js.error);
  CHECK(ti3.default_prevented);
  CHECK(engine.core().node_plain_text(inp_status_id) == "val=a;sub=");

  auto ti4 = engine.dispatch_key_down(input_id, KeyEvent{"Enter"});
  REQUIRE_MESSAGE(ti4.js.ok, ti4.js.error);
  CHECK_FALSE(ti4.default_prevented);
  CHECK(engine.core().node_plain_text(inp_status_id) == "val=a;sub=a");
}

TEST_CASE("HeadlessEngine: element refs expose focus() and blur() emitting onFocus/onBlur and MountSetFocus") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, append, insert, cond, component } from "cppsh:rt";

const log = signal("");
const showTemp = signal(true);

function pushLog(entry) {
  log.update((prev) => (prev ? prev + "|" + entry : entry));
}

function App() {
  const refA = signal(null);
  const refB = { current: null };
  let tempRef = null;

  const root = element("view");

  const btnA = element("view");
  prop(btnA, "style", { focusable: true });
  prop(btnA, "onFocus", () => pushLog("focus:A"));
  prop(btnA, "onBlur", () => pushLog("blur:A"));
  prop(btnA, "onKeyDown", (ev) => pushLog("key:A:" + ev.key));
  prop(btnA, "ref", refA);
  append(root, btnA);

  const btnB = element("view");
  prop(btnB, "style", { focusable: true });
  prop(btnB, "onFocus", () => pushLog("focus:B"));
  prop(btnB, "onBlur", () => pushLog("blur:B"));
  prop(btnB, "onKeyDown", (ev) => pushLog("key:B:" + ev.key));
  prop(btnB, "ref", refB);
  append(root, btnB);

  insert(root, cond(() => showTemp(), () => {
    const t = element("view");
    prop(t, "style", { focusable: true });
    prop(t, "onFocus", () => pushLog("focus:T"));
    prop(t, "onBlur", () => pushLog("blur:T"));
    prop(t, "ref", (el) => { tempRef = el; });
    return t;
  }));

  // Control buttons to trigger programmatic ref calls
  const cmdFocusA = element("view");
  prop(cmdFocusA, "onPress", () => refA().focus());
  append(root, cmdFocusA);

  const cmdFocusB = element("view");
  prop(cmdFocusB, "onPress", () => refB.current.focus());
  append(root, cmdFocusB);

  const cmdBlurA = element("view");
  prop(cmdBlurA, "onPress", () => refA().blur());
  append(root, cmdBlurA);

  const cmdBlurB = element("view");
  prop(cmdBlurB, "onPress", () => refB.current.blur());
  append(root, cmdBlurB);

  const cmdFocusTemp = element("view");
  prop(cmdFocusTemp, "onPress", () => tempRef && tempRef.focus());
  append(root, cmdFocusTemp);

  const cmdHideTemp = element("view");
  prop(cmdHideTemp, "onPress", () => {
    showTemp.set(false);
    if (tempRef) {
      tempRef.focus();
      tempRef.blur();
    }
  });
  append(root, cmdHideTemp);

  const out = element("text");
  insert(out, () => log());
  append(root, out);

  return root;
}

mount(() => component(Window, { id: "main", title: "Focus", children: App }));
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kBundle, "focus.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> focusable_ids;
  std::vector<NodeId> cmd_ids;
  NodeId log_text_id = kInvalidNodeId;

  for (const auto& item : init.batch.items) {
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->style.focusable) focusable_ids.push_back(st->id);
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) cmd_ids.push_back(m->id);
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      log_text_id = tl->id;
    }
  }

  REQUIRE(focusable_ids.size() == 3);  // btnA, btnB, temp
  REQUIRE(cmd_ids.size() == 6);
  REQUIRE(log_text_id != kInvalidNodeId);

  NodeId btn_a = focusable_ids[0];
  NodeId btn_b = focusable_ids[1];
  NodeId btn_t = focusable_ids[2];
  NodeId cmd_focus_a = cmd_ids[0];
  NodeId cmd_focus_b = cmd_ids[1];
  NodeId cmd_blur_a = cmd_ids[2];
  NodeId cmd_blur_b = cmd_ids[3];
  NodeId cmd_focus_t = cmd_ids[4];
  NodeId cmd_hide_t = cmd_ids[5];

  auto find_mount_focus = [](const MountBatch& b) -> std::optional<NodeId> {
    std::optional<NodeId> res;
    for (const auto& item : b.items) {
      if (auto* f = std::get_if<MountSetFocus>(&item)) res = f->id;
    }
    return res;
  };

  CHECK(engine.focused_node() == kInvalidNodeId);

  // 1. Focus A via signal ref
  auto t1 = engine.dispatch_press(cmd_focus_a);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK(engine.focused_node() == btn_a);
  CHECK(find_mount_focus(t1.batch) == btn_a);
  CHECK(engine.core().node_plain_text(log_text_id) == "focus:A");

  // Focused-target dispatch (no explicit node_id) routes to btnA
  auto tk1 = engine.dispatch_key_down(KeyEvent{"a"});
  REQUIRE_MESSAGE(tk1.js.ok, tk1.js.error);
  CHECK(engine.core().node_plain_text(log_text_id) == "focus:A|key:A:a");

  // 2. Focusing A again is idempotent (no duplicate onBlur/onFocus)
  auto t1_dup = engine.dispatch_press(cmd_focus_a);
  REQUIRE_MESSAGE(t1_dup.js.ok, t1_dup.js.error);
  CHECK(engine.focused_node() == btn_a);
  CHECK(engine.core().node_plain_text(log_text_id) == "focus:A|key:A:a");

  // 3. Focus B via object ref -> blurs A then focuses B
  auto t2 = engine.dispatch_press(cmd_focus_b);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(engine.focused_node() == btn_b);
  CHECK(find_mount_focus(t2.batch) == btn_b);
  CHECK(engine.core().node_plain_text(log_text_id) == "focus:A|key:A:a|blur:A|focus:B");

  // Focused-target dispatch now routes to btnB
  auto tk2 = engine.dispatch_key_down(KeyEvent{"b"});
  REQUIRE_MESSAGE(tk2.js.ok, tk2.js.error);
  CHECK(engine.core().node_plain_text(log_text_id) == "focus:A|key:A:a|blur:A|focus:B|key:B:b");

  // 4. Calling blur() on non-focused A is a no-op
  auto t3 = engine.dispatch_press(cmd_blur_a);
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  CHECK(engine.focused_node() == btn_b);
  CHECK_FALSE(find_mount_focus(t3.batch).has_value());

  // 5. Calling blur() on focused B clears focus and emits MountSetFocus{kInvalidNodeId}
  auto t4 = engine.dispatch_press(cmd_blur_b);
  REQUIRE_MESSAGE(t4.js.ok, t4.js.error);
  CHECK(engine.focused_node() == kInvalidNodeId);
  CHECK(find_mount_focus(t4.batch) == kInvalidNodeId);
  CHECK(engine.core().node_plain_text(log_text_id) ==
        "focus:A|key:A:a|blur:A|focus:B|key:B:b|blur:B");

  // 6. Focus temp node, then unmount it and call stale ref.focus()/blur() safely
  auto t5 = engine.dispatch_press(cmd_focus_t);
  REQUIRE_MESSAGE(t5.js.ok, t5.js.error);
  CHECK(engine.focused_node() == btn_t);

  auto t6 = engine.dispatch_press(cmd_hide_t);
  REQUIRE_MESSAGE(t6.js.ok, t6.js.error);
  CHECK(engine.focused_node() == kInvalidNodeId);
}

TEST_CASE("HeadlessEngine: modal Overlay traps Tab/Shift+Tab focus and restores previous focus on dismiss") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, append, insert, cond, component } from "cppsh:rt";

const modal1Open = signal(false);
const modal2Open = signal(false);
const nonModalOpen = signal(false);
const blockTab = signal(false);
const blockEsc = signal(false);
const log = signal("");

function pushLog(entry) {
  log.update((prev) => (prev ? prev + "|" + entry : entry));
}

function App() {
  const outsideRef = signal(null);
  const root = element("view");

  const outside1 = element("view");
  prop(outside1, "style", { focusable: true });
  prop(outside1, "onFocus", () => pushLog("focus:out1"));
  prop(outside1, "onBlur", () => pushLog("blur:out1"));
  prop(outside1, "ref", outsideRef);
  append(root, outside1);

  const outside2 = element("view");
  prop(outside2, "style", { focusable: true });
  prop(outside2, "onFocus", () => pushLog("focus:out2"));
  prop(outside2, "onBlur", () => pushLog("blur:out2"));
  append(root, outside2);

  // Control buttons
  const cmdFocusOut1 = element("view");
  prop(cmdFocusOut1, "onPress", () => outsideRef().focus());
  append(root, cmdFocusOut1);

  const cmdOpenM1 = element("view");
  prop(cmdOpenM1, "onPress", () => modal1Open.set(true));
  append(root, cmdOpenM1);

  const cmdOpenM2 = element("view");
  prop(cmdOpenM2, "onPress", () => modal2Open.set(true));
  append(root, cmdOpenM2);

  const cmdCloseM2 = element("view");
  prop(cmdCloseM2, "onPress", () => modal2Open.set(false));
  append(root, cmdCloseM2);

  const cmdToggleBlockTab = element("view");
  prop(cmdToggleBlockTab, "onPress", () => blockTab.update((v) => !v));
  append(root, cmdToggleBlockTab);

  const cmdToggleBlockEsc = element("view");
  prop(cmdToggleBlockEsc, "onPress", () => blockEsc.update((v) => !v));
  append(root, cmdToggleBlockEsc);

  const cmdOpenNonModal = element("view");
  prop(cmdOpenNonModal, "onPress", () => nonModalOpen.set(true));
  append(root, cmdOpenNonModal);

  // Modal 1
  insert(root, cond(() => modal1Open(), () => {
    const ov = element("overlay");
    prop(ov, "modal", true);
    prop(ov, "onDismiss", () => {
      pushLog("dismiss:m1");
      modal1Open.set(false);
    });
    prop(ov, "onKeyDown", (ev) => {
      if (ev.key === "Tab" && blockTab()) ev.preventDefault();
      if (ev.key === "Escape" && blockEsc()) ev.preventDefault();
    });

    const m1a = element("view");
    prop(m1a, "style", { focusable: true });
    prop(m1a, "onFocus", () => pushLog("focus:m1a"));
    prop(m1a, "onBlur", () => pushLog("blur:m1a"));
    append(ov, m1a);

    const m1b = element("input");
    prop(m1b, "onFocus", () => pushLog("focus:m1b"));
    prop(m1b, "onBlur", () => pushLog("blur:m1b"));
    append(ov, m1b);

    return ov;
  }));

  // Nested Modal 2 with explicit child ref.focus()
  insert(root, cond(() => modal2Open(), () => {
    const ov2 = element("overlay");
    prop(ov2, "modal", true);
    prop(ov2, "onDismiss", () => {
      pushLog("dismiss:m2");
      modal2Open.set(false);
    });

    const m2a = element("view");
    prop(m2a, "style", { focusable: true });
    prop(m2a, "onFocus", () => pushLog("focus:m2a"));
    prop(m2a, "onBlur", () => pushLog("blur:m2a"));
    append(ov2, m2a);

    const m2b = element("view");
    prop(m2b, "style", { focusable: true });
    prop(m2b, "onFocus", () => pushLog("focus:m2b"));
    prop(m2b, "onBlur", () => pushLog("blur:m2b"));
    prop(m2b, "ref", (el) => el.focus());
    append(ov2, m2b);

    return ov2;
  }));

  // Non-modal overlay should NOT steal focus or trap Tab
  insert(root, cond(() => nonModalOpen(), () => {
    const ov = element("overlay");
    prop(ov, "modal", false);
    const nb = element("view");
    prop(nb, "style", { focusable: true });
    prop(nb, "onFocus", () => pushLog("focus:nonmodal"));
    append(ov, nb);
    return ov;
  }));

  const out = element("text");
  insert(out, () => log());
  append(root, out);

  return root;
}

mount(() => component(Window, { id: "main", title: "ModalTrap", children: App }));
)js";

  HeadlessEngine engine;
  auto init = engine.load_module(kBundle, "modal_trap.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> focusables;
  std::vector<NodeId> cmds;
  NodeId log_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->style.focusable) focusables.push_back(st->id);
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) cmds.push_back(m->id);
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      log_id = tl->id;
    }
  }

  REQUIRE(focusables.size() == 2);
  REQUIRE(cmds.size() == 7);
  REQUIRE(log_id != kInvalidNodeId);

  NodeId out1 = focusables[0];
  NodeId out2 = focusables[1];
  NodeId cmd_focus_out1 = cmds[0];
  NodeId cmd_open_m1 = cmds[1];
  NodeId cmd_open_m2 = cmds[2];
  NodeId cmd_close_m2 = cmds[3];
  NodeId cmd_toggle_block_tab = cmds[4];
  NodeId cmd_toggle_block_esc = cmds[5];
  NodeId cmd_open_non_modal = cmds[6];

  // Focus out1 first
  REQUIRE(engine.dispatch_press(cmd_focus_out1).js.ok);
  CHECK(engine.focused_node() == out1);

  // Non-modal overlay does NOT steal focus from out1
  REQUIRE(engine.dispatch_press(cmd_open_non_modal).js.ok);
  CHECK(engine.focused_node() == out1);

  // Open Modal 1 -> auto-focuses m1a (first focusable inside modal) and blurs out1
  auto t_open1 = engine.dispatch_press(cmd_open_m1);
  REQUIRE_MESSAGE(t_open1.js.ok, t_open1.js.error);

  NodeId m1a = kInvalidNodeId;
  NodeId m1b = kInvalidNodeId;
  for (const auto& item : t_open1.batch.items) {
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->style.focusable) m1a = st->id;
    }
    if (auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Input) m1b = cr->id;
    }
  }
  REQUIRE(m1a != kInvalidNodeId);
  REQUIRE(m1b != kInvalidNodeId);
  CHECK(engine.focused_node() == m1a);

  // Tab cycles m1a -> m1b -> m1a (strictly trapped inside Modal 1; never escapes to out1/out2)
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Tab"}).js.ok);
  CHECK(engine.focused_node() == m1b);

  REQUIRE(engine.dispatch_key_down(KeyEvent{"Tab"}).js.ok);
  CHECK(engine.focused_node() == m1a);

  // Shift+Tab cycles backward m1a -> m1b -> m1a
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Tab", false, /*shift=*/true}).js.ok);
  CHECK(engine.focused_node() == m1b);

  REQUIRE(engine.dispatch_key_down(KeyEvent{"ISO_Left_Tab", false, /*shift=*/true}).js.ok);
  CHECK(engine.focused_node() == m1a);

  // Attempting to focus outside node while modal is open is trapped inside modal
  REQUIRE(engine.dispatch_focus(out2).js.ok);
  CHECK(engine.focused_node() == m1a);

  // preventDefault() on Tab suppresses focus movement
  REQUIRE(engine.dispatch_press(cmd_toggle_block_tab).js.ok);
  auto t_blocked_tab = engine.dispatch_key_down(KeyEvent{"Tab"});
  CHECK(t_blocked_tab.default_prevented);
  CHECK(engine.focused_node() == m1a);
  REQUIRE(engine.dispatch_press(cmd_toggle_block_tab).js.ok);

  // Move focus to m1b, then open Nested Modal 2 (which explicitly calls ref.focus() on m2b!)
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Tab"}).js.ok);
  CHECK(engine.focused_node() == m1b);

  auto t_open2 = engine.dispatch_press(cmd_open_m2);
  REQUIRE_MESSAGE(t_open2.js.ok, t_open2.js.error);
  std::vector<NodeId> m2_focusables;
  for (const auto& item : t_open2.batch.items) {
    if (auto* st = std::get_if<MountSetViewStyle>(&item)) {
      if (st->style.focusable) m2_focusables.push_back(st->id);
    }
  }
  REQUIRE(m2_focusables.size() == 2);
  NodeId m2a = m2_focusables[0];
  NodeId m2b = m2_focusables[1];
  // Child ref.focus() on m2b is preserved (not clobbered by auto-focus of m2a)
  CHECK(engine.focused_node() == m2b);

  // Tab wraps m2b -> m2a -> m2b inside Modal 2
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Tab"}).js.ok);
  CHECK(engine.focused_node() == m2a);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Tab"}).js.ok);
  CHECK(engine.focused_node() == m2b);

  // Dismiss Modal 2 -> restores focus to m1b (what was focused before Modal 2 opened!)
  auto t_close2 = engine.dispatch_press(cmd_close_m2);
  REQUIRE_MESSAGE(t_close2.js.ok, t_close2.js.error);
  CHECK(engine.focused_node() == m1b);

  // Escape with preventDefault() does NOT dismiss Modal 1
  REQUIRE(engine.dispatch_press(cmd_toggle_block_esc).js.ok);
  auto t_esc_blocked = engine.dispatch_key_down(KeyEvent{"Escape"});
  CHECK(t_esc_blocked.default_prevented);
  CHECK(engine.focused_node() == m1b);
  REQUIRE(engine.dispatch_press(cmd_toggle_block_esc).js.ok);

  // Escape without preventDefault() fires onDismiss -> closes Modal 1 -> restores focus to out1!
  auto t_esc = engine.dispatch_key_down(KeyEvent{"Escape"});
  REQUIRE_MESSAGE(t_esc.js.ok, t_esc.js.error);
  CHECK_FALSE(t_esc.default_prevented);
  CHECK(engine.focused_node() == out1);

  bool saw_restore_mount_focus = false;
  for (const auto& item : t_esc.batch.items) {
    if (auto* f = std::get_if<MountSetFocus>(&item)) {
      if (f->id == out1) saw_restore_mount_focus = true;
    }
  }
  CHECK(saw_restore_mount_focus);
}

TEST_CASE("Engine: dual-thread keyboard bubbling, keyUp, and programmatic MountSetFocus") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, append, insert, component } from "cppsh:rt";

const status = signal("init");

function App() {
  const root = element("view");
  const child = element("view");
  prop(child, "style", { focusable: true });
  prop(child, "onKeyDown", (ev) => status.set("down:" + ev.key));
  prop(child, "onKeyUp", (ev) => status.set("up:" + ev.key));
  prop(child, "ref", (el) => el.focus());
  append(root, child);

  const label = element("text");
  insert(label, () => status());
  append(root, label);
  return root;
}

mount(() => component(Window, { id: "main", title: "AsyncKeys", children: App }));
)js";

  std::mutex mu;
  std::condition_variable cv;
  bool saw_focus_mount = false;
  std::string last_text;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.on_mount = [&](MountBatch b) {
    {
      std::lock_guard lock(mu);
      for (const auto& item : b.items) {
        if (auto* f = std::get_if<MountSetFocus>(&item)) {
          if (f->id != kInvalidNodeId) saw_focus_mount = true;
        }
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout) last_text = tl->layout->content.plain_text();
        }
      }
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string e) {
    {
      std::lock_guard lock(mu);
      errors.push_back(std::move(e));
    }
    cv.notify_all();
  };

  {
    Engine engine(std::move(cfg));
    engine.load_module(kBundle, "async_keys.js");

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return saw_focus_mount; }));
    }

    engine.dispatch_key_down(KeyEvent{"Enter"});
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return last_text == "down:Enter"; }));
    }

    engine.dispatch_key_up(KeyEvent{"Enter"});
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return last_text == "up:Enter"; }));
    }
  }

  CHECK(errors.empty());
}

TEST_CASE("Hoisted template/clone nested focusables & ref.focus() modal focus-trap enforcement") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, append, template, clone, cond, insert } from "cppsh:rt";

const modalOpen = signal(false);
const log = signal("");
const push = (s) => log.update((p) => (p ? p + "|" + s : s));

// Hoisted static subtree with a focusable leaf nested 2 levels below the template root!
const nestedTmpl = template([
  "view",
  { width: 200, height: 80 },
  [
    "view",
    { padding: 4 },
    ["view", { width: 80, height: 24, focusable: true }],
  ],
]);

let outsideRef = null;

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300 });

  const outside = element("view");
  prop(outside, "style", { focusable: true, width: 80, height: 24 });
  prop(outside, "onFocus", () => push("outside-focus"));
  prop(outside, "ref", (el) => { outsideRef = el; });
  append(root, outside);

  // Hoisted nested template inside main tree
  append(root, clone(nestedTmpl));

  // Toggle button to open modal + attempt escaping via outsideRef.focus()
  const openBtn = element("view");
  prop(openBtn, "onPress", () => modalOpen.set(true));
  append(root, openBtn);

  const escapeBtn = element("view");
  prop(escapeBtn, "onPress", () => {
    if (outsideRef) outsideRef.focus();
  });
  append(root, escapeBtn);

  // Modal overlay whose focusable is nested inside a hoisted template/clone subtree!
  insert(
    root,
    cond(
      () => modalOpen(),
      () => {
        const ov = element("overlay");
        prop(ov, "modal", true);
        append(ov, clone(nestedTmpl));
        return ov;
      }
    )
  );

  const out = element("text");
  insert(out, () => log());
  append(root, out);

  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kBundle, "template_focus_trap.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> press_btns;
  NodeId outside_id = kInvalidNodeId;
  NodeId cloned_focusable_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) press_btns.push_back(em->id);
      if (em->mask.has(EventMask::kFocus)) outside_id = em->id;
    }
    if (const auto* vs = std::get_if<MountSetViewStyle>(&item)) {
      if (vs->style.focusable && vs->id != outside_id) {
        cloned_focusable_id = vs->id;
      }
    }
  }
  REQUIRE(press_btns.size() == 2);
  REQUIRE(outside_id != kInvalidNodeId);
  REQUIRE(cloned_focusable_id != kInvalidNodeId);

  // 1. Tab traversal discovers the focusable nested 2 levels deep inside hoisted template/clone!
  REQUIRE(engine.dispatch_focus(outside_id).js.ok);
  REQUIRE(engine.js().focused_node() == outside_id);

  auto t_tab = engine.dispatch_key_down(kInvalidNodeId, KeyEvent{"Tab"});
  REQUIRE_MESSAGE(t_tab.js.ok, t_tab.js.error);
  CHECK(engine.js().focused_node() == cloned_focusable_id);

  // 2. Open modal overlay -> modal discovers its own nested template focusable automatically
  auto t_open = engine.dispatch_press(press_btns[0]);
  REQUIRE_MESSAGE(t_open.js.ok, t_open.js.error);
  NodeId modal_focus_id = engine.js().focused_node();
  CHECK(modal_focus_id != kInvalidNodeId);
  CHECK(modal_focus_id != outside_id);
  CHECK(modal_focus_id != cloned_focusable_id);

  // 3. Calling outsideRef.focus() while modal is open MUST stay trapped inside the modal!
  auto t_escape = engine.dispatch_press(press_btns[1]);
  REQUIRE_MESSAGE(t_escape.js.ok, t_escape.js.error);
  CHECK(engine.js().focused_node() == modal_focus_id);
}
