#include "cppsh/core/keymap.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <vector>

using namespace cppsh;

namespace {

std::optional<std::string> latest_text_for(const MountBatch& batch, NodeId id) {
  std::optional<std::string> out;
  for (const auto& item : batch.items) {
    if (const auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->id == id && tl->layout) out = tl->layout->content.plain_text();
    }
  }
  return out;
}

std::optional<std::optional<TooltipConfig>> latest_tooltip_for(const MountBatch& batch, NodeId id) {
  std::optional<std::optional<TooltipConfig>> out;
  for (const auto& item : batch.items) {
    if (const auto* tt = std::get_if<MountSetTooltip>(&item)) {
      if (tt->id == id) out = tt->tooltip;
    }
  }
  return out;
}

}  // namespace

TEST_CASE("Keystroke::parse and matches handle mod, modifiers, aliases, and symbols") {
  auto k1 = Keystroke::parse("mod+k");
  REQUIRE(k1.has_value());
  CHECK(k1->matches(KeyEvent{"k", true, false, false, false, false}));
  CHECK(k1->matches(KeyEvent{"K", false, false, false, true, false}));
  CHECK_FALSE(k1->matches(KeyEvent{"k", false, false, false, false, false}));
  CHECK_FALSE(k1->matches(KeyEvent{"k", true, true, false, false, false}));

  auto k2 = Keystroke::parse("ctrl+shift+p");
  REQUIRE(k2.has_value());
  CHECK(k2->matches(KeyEvent{"P", true, true, false, false, false}));
  CHECK_FALSE(k2->matches(KeyEvent{"p", true, false, false, false, false}));

  auto k3 = Keystroke::parse("alt+up");
  REQUIRE(k3.has_value());
  CHECK(k3->matches(KeyEvent{"ArrowUp", false, false, true, false, false}));

  auto k4 = Keystroke::parse("esc");
  REQUIRE(k4.has_value());
  CHECK(k4->matches(KeyEvent{"Escape", false, false, false, false, false}));

  auto k5 = Keystroke::parse("?");
  REQUIRE(k5.has_value());
  CHECK(k5->matches(KeyEvent{"?", false, true, false, false, false}));

  CHECK_FALSE(Keystroke::parse("").has_value());
  CHECK_FALSE(Keystroke::parse("bogus+k").has_value());
}

TEST_CASE("Input programmatic selection, insertText with undo, onSelectionChange, and Pango highlights") {
  constexpr const char* kJs = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, insert, append } from "cppsh:rt";

const val = signal("Hello @core.cpp world");
const selLog = signal("none");
let inpRef = null;

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 200 });

  const inp = element("input");
  prop(inp, "style", { width: 360, height: 40, fontSize: 13 });
  prop(inp, "ref", (el) => { inpRef = el; });
  bindProp(inp, "value", () => val());
  prop(inp, "onChangeText", (t) => val.set(t));
  prop(inp, "onSelectionChange", (s) => selLog.set(`${s.start}:${s.end}`));
  bindProp(inp, "highlights", () => {
    const s = val();
    const at = s.indexOf("@");
    if (at < 0) return [];
    let end = s.indexOf(" ", at);
    if (end < 0) end = s.length;
    return [{
      start: at,
      end,
      color: "#3b82f6",
      backgroundColor: "rgba(59,130,246,0.18)",
      fontWeight: 600,
      borderRadius: 4,
      paddingHorizontal: 3,
    }];
  });
  append(root, inp);

  const btnReplace = element("view");
  prop(btnReplace, "onPress", () => {
    inpRef?.setSelection(6, 15);
    const cur = inpRef?.getSelection();
    selLog.set(`got=${cur?.start}:${cur?.end}`);
    inpRef?.insertText("@main.cpp", { replaceStart: 6, replaceEnd: 15 });
  });
  append(root, btnReplace);

  const btnEmoji = element("view");
  prop(btnEmoji, "onPress", () => {
    val.set("Hi 🚀 @a");
    queueMicrotask(() => {
      // "Hi " (3) + "🚀" (2 UTF-16 units) + " " (1) = 6 -> "@a" is [6, 8]
      inpRef?.setSelection(6, 8);
      inpRef?.insertText("@z", { replaceStart: 6, replaceEnd: 8 });
    });
  });
  append(root, btnEmoji);

  const out = element("text");
  insert(out, () => `${val()}|${selLog()}`);
  append(root, out);

  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{400.0f, 200.0f});
  auto init = engine.load_module(kJs, "input_highlights.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId inp_id = kInvalidNodeId;
  std::vector<NodeId> buttons;
  NodeId out_text = kInvalidNodeId;
  std::shared_ptr<const PreparedText> input_prepared;

  for (const auto& item : init.batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::Input) inp_id = cv->id;
      if (cv->kind == ViewKind::Text) out_text = cv->id;
    } else if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) buttons.push_back(em->id);
    } else if (const auto* is = std::get_if<MountSetInputState>(&item)) {
      if (is->id == inp_id) input_prepared = is->state.text_layout;
    }
  }
  REQUIRE(inp_id != kInvalidNodeId);
  REQUIRE(buttons.size() == 2);
  REQUIRE(out_text != kInvalidNodeId);
  REQUIRE(input_prepared != nullptr);

  // Initial Pango layout should split into 3 spans: "Hello ", "@core.cpp" (styled), " world".
  REQUIRE(input_prepared->content.spans.size() == 3);
  CHECK(input_prepared->content.spans[0].text == "Hello ");
  CHECK(input_prepared->content.spans[1].text == "@core.cpp");
  CHECK(input_prepared->content.spans[1].style.font_weight == FontWeight::SemiBold);
  CHECK(input_prepared->content.spans[1].style.color == *Color::parse("#3b82f6"));
  CHECK(input_prepared->content.spans[2].text == " world");

  // Trigger programmatic setSelection + insertText replacement!
  auto t1 = engine.dispatch_press(buttons[0]);
  REQUIRE(t1.js.ok);
  auto txt1 = latest_text_for(t1.batch, out_text);
  REQUIRE(txt1.has_value());
  CHECK(txt1->find("Hello @main.cpp world|") == 0);
  // Caret moved right after "@main.cpp" (offset 15) and onSelectionChange delivered 15:15.
  CHECK(txt1->find("|15:15") != std::string::npos);

  // Undo (Ctrl+Z) on the focused Input must cleanly restore "@core.cpp"!
  auto focus_res = engine.dispatch_focus(inp_id);
  REQUIRE(focus_res.js.ok);
  auto undo_res = engine.dispatch_key_down(inp_id, KeyEvent{"z", true, false, false, false, false});
  REQUIRE(undo_res.js.ok);
  CHECK(engine.core().input_text(inp_id) == "Hello @core.cpp world");

  // UTF-16 surrogate pair replacement ("Hi 🚀 @a" -> "Hi 🚀 @z")
  auto t2 = engine.dispatch_press(buttons[1]);
  REQUIRE(t2.js.ok);
  CHECK(engine.core().input_text(inp_id) == "Hi 🚀 @z");
}

TEST_CASE("Tooltip prop emits MountSetTooltip with string shorthand, options object, and clearing") {
  constexpr const char* kJs = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const tip = signal("Search (Ctrl+F)");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 300, height: 100 });

  const btn = element("view");
  bindProp(btn, "tooltip", () => tip());
  prop(btn, "onPress", () => {
    if (typeof tip() === "string") {
      tip.set({ content: "Refresh", delay: 250, placement: "bottom" });
    } else {
      tip.set(null);
    }
  });
  append(root, btn);
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{300.0f, 100.0f});
  auto init = engine.load_module(kJs, "tooltip.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId btn_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) btn_id = em->id;
    }
  }
  REQUIRE(btn_id != kInvalidNodeId);

  auto tt0 = latest_tooltip_for(init.batch, btn_id);
  REQUIRE(tt0.has_value());
  REQUIRE(tt0->has_value());
  CHECK((*tt0)->content == "Search (Ctrl+F)");
  CHECK((*tt0)->delay_ms == 500);
  CHECK((*tt0)->placement == PopoverPlacement::Top);

  auto t1 = engine.dispatch_press(btn_id);
  auto tt1 = latest_tooltip_for(t1.batch, btn_id);
  REQUIRE(tt1.has_value());
  REQUIRE(tt1->has_value());
  CHECK((*tt1)->content == "Refresh");
  CHECK((*tt1)->delay_ms == 250);
  CHECK((*tt1)->placement == PopoverPlacement::Bottom);

  auto t2 = engine.dispatch_press(btn_id);
  auto tt2 = latest_tooltip_for(t2.batch, btn_id);
  REQUIRE(tt2.has_value());
  CHECK_FALSE(tt2->has_value());
}

TEST_CASE("FocusScope traps Tab cycling and restores focus on unmount; registerKeymap respects when") {
  constexpr const char* kJs = R"js(
import { mount, signal, FocusScope, registerKeymap, If } from "cppsh";
import { element, prop, insert, append } from "cppsh:rt";

const open = signal(false);
const log = signal("");
let outsideBtn = null;
let inputEl = null;

mount(() => {
  registerKeymap([
    {
      keys: "mod+k",
      when: "always",
      handler: () => {
        open.update((v) => !v);
        log.update((s) => s + "K");
      },
    },
    {
      keys: "/",
      when: "notEditing",
      handler: () => {
        log.update((s) => s + "S");
      },
    },
    {
      keys: "ctrl+enter",
      when: "editing",
      handler: () => {
        log.update((s) => s + "E");
      },
    },
  ]);

  const root = element("view");
  prop(root, "style", { width: 400, height: 300 });

  const outBtn = element("view");
  prop(outBtn, "style", { width: 80, height: 28, focusable: true });
  prop(outBtn, "ref", (el) => { outsideBtn = el; });
  append(root, outBtn);

  const inp = element("input");
  prop(inp, "style", { width: 200, height: 28 });
  prop(inp, "ref", (el) => { inputEl = el; });
  append(root, inp);

  const scopeSlot = If({
    get when() { return open(); },
    children: () => FocusScope({
      trapped: true,
      restoreFocus: true,
      autoFocus: true,
      children: [
        (() => {
          const a = element("view");
          prop(a, "style", { width: 60, height: 24, focusable: true });
          return a;
        })(),
        (() => {
          const b = element("view");
          prop(b, "style", { width: 60, height: 24, focusable: true });
          return b;
        })(),
      ],
    }),
  });
  append(root, scopeSlot);

  const status = element("text");
  insert(status, () => log());
  append(root, status);

  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kJs, "focus_scope_keymap.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> views;
  NodeId inp_id = kInvalidNodeId;
  NodeId status_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item)) {
      if (cv->kind == ViewKind::View) views.push_back(cv->id);
      if (cv->kind == ViewKind::Input) inp_id = cv->id;
      if (cv->kind == ViewKind::Text) status_id = cv->id;
    }
  }
  REQUIRE(views.size() >= 2);
  NodeId out_btn = views[1];
  REQUIRE(inp_id != kInvalidNodeId);

  // Focus outside button, test "/" (notEditing -> fires) and Ctrl+Enter (editing -> skipped).
  engine.dispatch_focus(out_btn);
  CHECK(engine.js().focused_node() == out_btn);

  auto k_slash = engine.dispatch_key_down(out_btn, KeyEvent{"/", false, false, false, false, false});
  REQUIRE(k_slash.js.ok);
  CHECK(k_slash.default_prevented);
  CHECK(latest_text_for(k_slash.batch, status_id) == "S");

  auto k_ce_outside = engine.dispatch_key_down(out_btn, KeyEvent{"Enter", true, false, false, false, false});
  REQUIRE(k_ce_outside.js.ok);
  CHECK_FALSE(k_ce_outside.default_prevented);

  // Focus <Input>: "/" must NOT hijack typing; Ctrl+Enter ("editing") MUST fire!
  engine.dispatch_focus(inp_id);
  auto k_slash_in = engine.dispatch_key_down(inp_id, KeyEvent{"/", false, false, false, false, false});
  REQUIRE(k_slash_in.js.ok);
  CHECK_FALSE(k_slash_in.default_prevented);
  CHECK(engine.core().input_text(inp_id) == "/");

  auto k_ce_in = engine.dispatch_key_down(inp_id, KeyEvent{"Enter", true, false, false, false, false});
  REQUIRE(k_ce_in.js.ok);
  CHECK(k_ce_in.default_prevented);
  CHECK(latest_text_for(k_ce_in.batch, status_id) == "SE");

  // Re-focus out_btn, then open FocusScope via Mod+K -> auto-focuses first child inside scope!
  engine.dispatch_focus(out_btn);
  auto open_res = engine.dispatch_key_down(out_btn, KeyEvent{"k", true, false, false, false, false});
  REQUIRE(open_res.js.ok);
  CHECK(open_res.default_prevented);
  NodeId first_in_scope = engine.js().focused_node();
  CHECK(first_in_scope != kInvalidNodeId);
  CHECK(first_in_scope != out_btn);
  CHECK(first_in_scope != inp_id);

  // Tab cycles to second child, then wraps back to first child (trapped inside FocusScope!).
  auto tab1 = engine.dispatch_key_down(first_in_scope, KeyEvent{"Tab", false, false, false, false, false});
  REQUIRE(tab1.js.ok);
  NodeId second_in_scope = engine.js().focused_node();
  CHECK(second_in_scope != first_in_scope);
  CHECK(second_in_scope != out_btn);

  auto tab2 = engine.dispatch_key_down(second_in_scope, KeyEvent{"Tab", false, false, false, false, false});
  REQUIRE(tab2.js.ok);
  CHECK(engine.js().focused_node() == first_in_scope);

  // Close FocusScope via Mod+K -> restores focus right back to `out_btn`!
  auto close_res = engine.dispatch_key_down(first_in_scope, KeyEvent{"k", true, false, false, false, false});
  REQUIRE(close_res.js.ok);
  CHECK(engine.js().focused_node() == out_btn);
}
