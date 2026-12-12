#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace cppsh;

namespace {

std::optional<InputRenderState> find_last_input_state(const MountBatch& batch, NodeId id) {
  std::optional<InputRenderState> out;
  for (const auto& item : batch.items) {
    if (const auto* st = std::get_if<MountSetInputState>(&item)) {
      if (st->id == id) out = st->state;
    }
  }
  return out;
}

NodeId find_first_input_id(const MountBatch& batch) {
  for (const auto& item : batch.items) {
    if (const auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Input) return cr->id;
    }
  }
  return kInvalidNodeId;
}

}  // namespace

TEST_CASE("HeadlessEngine + PangoTextEngine: multiline Input auto-grows up to maxHeight and scrolls internally") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const text = signal("Hello");

function App() {
  const root = element("view");
  prop(root, "style", { width: 240, padding: 10 });

  const inp = element("input");
  prop(inp, "multiline", true);
  prop(inp, "maxHeight", 84);
  bindProp(inp, "value", () => text());
  prop(inp, "onChangeText", (v) => text.set(v));
  prop(inp, "style", {
    width: 220,
    padding: 8,
    fontSize: 16,
    lineHeight: 20,
  });
  append(root, inp);

  const setTwoLines = element("view");
  prop(setTwoLines, "onPress", () => text.set("Line 1\nLine 2"));
  append(root, setTwoLines);

  const setManyLines = element("view");
  prop(setManyLines, "onPress", () =>
    text.set("Line 1\nLine 2\nLine 3\nLine 4\nLine 5\nLine 6\nLine 7\nLine 8")
  );
  append(root, setManyLines);

  return root;
}

mount(App);
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{300.0f, 400.0f});

  auto init = engine.load_module(kBundle, "multiline_grow.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId input_id = find_first_input_id(init.batch);
  REQUIRE(input_id != kInvalidNodeId);

  std::vector<NodeId> press_ids;
  for (const auto& item : init.batch.items) {
    if (const auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) press_ids.push_back(m->id);
    }
  }
  REQUIRE(press_ids.size() == 2);
  NodeId btn_two = press_ids[0];
  NodeId btn_many = press_ids[1];

  auto frame1 = engine.core().node_frame(input_id);
  REQUIRE(frame1.has_value());
  CHECK(frame1->width == doctest::Approx(220.0f));
  CHECK(frame1->height > 20.0f);
  CHECK(frame1->height < 84.0f);

  auto st1 = find_last_input_state(init.batch, input_id);
  REQUIRE(st1.has_value());
  CHECK(st1->multiline);
  CHECK(st1->text_layout != nullptr);
  CHECK(st1->text_layout->has_shaped_runs);
  CHECK(st1->scroll_offset.y == doctest::Approx(0.0f));

  // Grow to 2 lines -> height increases, still under maxHeight
  auto t2 = engine.dispatch_press(btn_two);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  auto frame2 = engine.core().node_frame(input_id);
  REQUIRE(frame2.has_value());
  CHECK(frame2->height > frame1->height + 10.0f);
  CHECK(frame2->height <= 84.0f);

  // Grow to 8 lines -> clamps at maxHeight (84), exposes overflow content_size,
  // and auto-scrolls to keep the caret at the end visible.
  auto t3 = engine.dispatch_press(btn_many);
  REQUIRE_MESSAGE(t3.js.ok, t3.js.error);
  auto frame3 = engine.core().node_frame(input_id);
  REQUIRE(frame3.has_value());
  CHECK(frame3->height == doctest::Approx(84.0f));

  auto st3 = find_last_input_state(t3.batch, input_id);
  REQUIRE(st3.has_value());
  Points inner_h = frame3->height - 16.0f;  // padding top + bottom = 8 + 8
  CHECK(st3->content_size.height > inner_h + 20.0f);
  Points expected_max_scroll = std::max(0.0f, st3->content_size.height - inner_h);
  CHECK(st3->scroll_offset.y == doctest::Approx(expected_max_scroll).epsilon(1.0f));

  // Scrolling above top clamps to 0
  auto ts0 = engine.dispatch_input_scroll(input_id, 0.0f, -9999.0f);
  REQUIRE_MESSAGE(ts0.js.ok, ts0.js.error);
  auto st_s0 = find_last_input_state(ts0.batch, input_id);
  REQUIRE(st_s0.has_value());
  CHECK(st_s0->scroll_offset.y == doctest::Approx(0.0f));

  // Internal vertical scroll updates scroll_offset cleanly without triggering Yoga layout
  auto ts1 = engine.dispatch_input_scroll(input_id, 0.0f, 32.0f);
  REQUIRE_MESSAGE(ts1.js.ok, ts1.js.error);
  auto st_s1 = find_last_input_state(ts1.batch, input_id);
  REQUIRE(st_s1.has_value());
  CHECK(st_s1->scroll_offset.y == doctest::Approx(32.0f));

  // Scrolling far past bottom clamps at content_size.height - inner_h
  auto ts2 = engine.dispatch_input_scroll(input_id, 0.0f, 9999.0f);
  REQUIRE_MESSAGE(ts2.js.ok, ts2.js.error);
  auto st_s2 = find_last_input_state(ts2.batch, input_id);
  REQUIRE(st_s2.has_value());
  CHECK(st_s2->scroll_offset.y == doctest::Approx(expected_max_scroll).epsilon(1.0f));
}

TEST_CASE("HeadlessEngine + PangoTextEngine: multiline Input intercepts Enter via preventDefault while Shift+Enter inserts newline") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, insert } from "cppsh:rt";

const draft = signal("");
const submitted = signal("");

function App() {
  const root = element("view");
  prop(root, "style", { width: 300, padding: 10 });

  const inp = element("input");
  prop(inp, "multiline", true);
  prop(inp, "maxHeight", 120);
  bindProp(inp, "value", () => draft());
  prop(inp, "onChangeText", (v) => draft.set(v));
  prop(inp, "onKeyDown", (ev) => {
    if (ev.key === "Enter" && !ev.shift) {
      ev.preventDefault();
      submitted.set(draft());
      draft.set("");
    }
  });
  prop(inp, "style", { width: 260, padding: 8, fontSize: 16, lineHeight: 20 });
  append(root, inp);

  const status = element("text");
  insert(status, () => `draft=${JSON.stringify(draft())}|sub=${JSON.stringify(submitted())}`);
  append(root, status);

  return root;
}

mount(App);
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{320.0f, 400.0f});

  auto init = engine.load_module(kBundle, "composer_keys.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId input_id = find_first_input_id(init.batch);
  NodeId status_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      status_id = tl->id;
    }
  }
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(status_id != kInvalidNodeId);

  auto h0 = engine.core().node_frame(input_id)->height;

  // Focus and type "Hi"
  REQUIRE(engine.dispatch_focus(input_id).js.ok);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"H"}).js.ok);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"i"}).js.ok);
  CHECK(engine.core().node_plain_text(status_id) == R"(draft="Hi"|sub="")");

  // Shift+Enter is NOT prevented -> inserts "\n" and grows composer height!
  auto t_shift_enter = engine.dispatch_key_down(KeyEvent{"Enter", false, /*shift=*/true});
  REQUIRE_MESSAGE(t_shift_enter.js.ok, t_shift_enter.js.error);
  CHECK_FALSE(t_shift_enter.default_prevented);
  CHECK(engine.core().node_plain_text(status_id) == R"(draft="Hi\n"|sub="")");

  auto h_after_newline = engine.core().node_frame(input_id)->height;
  CHECK(h_after_newline > h0 + 10.0f);

  // Type second line "OK"
  REQUIRE(engine.dispatch_key_down(KeyEvent{"O"}).js.ok);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"K"}).js.ok);
  CHECK(engine.core().node_plain_text(status_id) == R"(draft="Hi\nOK"|sub="")");

  // Plain Enter calls preventDefault() -> submits "Hi\nOK", clears draft (does NOT append "\n"), shrinks height back!
  auto t_enter = engine.dispatch_key_down(KeyEvent{"Enter"});
  REQUIRE_MESSAGE(t_enter.js.ok, t_enter.js.error);
  CHECK(t_enter.default_prevented);
  CHECK(engine.core().node_plain_text(status_id) == R"(draft=""|sub="Hi\nOK")");
  CHECK(engine.core().node_frame(input_id)->height == doctest::Approx(h0));
}

TEST_CASE("HeadlessEngine + PangoTextEngine: caret navigation, wrapped lines, UTF-8, selection, clipboard, and undo/redo") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const text = signal("alpha beta gamma delta");

function App() {
  const root = element("view");
  prop(root, "style", { width: 200, padding: 10 });

  const inp = element("input");
  prop(inp, "multiline", true);
  prop(inp, "maxHeight", 160);
  bindProp(inp, "value", () => text());
  prop(inp, "onChangeText", (v) => text.set(v));
  prop(inp, "style", {
    width: 120,  // narrow enough to wrap "alpha beta gamma delta" onto multiple visual lines
    padding: 8,
    fontSize: 16,
    lineHeight: 20,
  });
  append(root, inp);
  return root;
}

mount(App);
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{240.0f, 300.0f});

  auto init = engine.load_module(kBundle, "edit_nav.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  NodeId input_id = find_first_input_id(init.batch);
  REQUIRE(input_id != kInvalidNodeId);

  auto st0 = find_last_input_state(init.batch, input_id);
  REQUIRE(st0.has_value());
  REQUIRE(st0->text_layout != nullptr);
  // Confirm Pango actually wrapped into >= 2 visual lines
  REQUIRE(st0->text_layout->lines.size() >= 2);
  const float last_line_y = st0->text_layout->lines.back().y;
  CHECK(st0->caret_rect.y == doctest::Approx(last_line_y));

  REQUIRE(engine.dispatch_focus(input_id).js.ok);

  // 1. ArrowUp moves caret up one visual wrapped line
  auto t_up = engine.dispatch_key_down(KeyEvent{"ArrowUp"});
  REQUIRE_MESSAGE(t_up.js.ok, t_up.js.error);
  auto st_up = find_last_input_state(t_up.batch, input_id);
  REQUIRE(st_up.has_value());
  CHECK(st_up->caret_rect.y < last_line_y - 1.0f);

  // 2. Home / End on visual line, and Ctrl+End to document end
  auto t_home = engine.dispatch_key_down(KeyEvent{"Home"});
  auto st_home = find_last_input_state(t_home.batch, input_id);
  REQUIRE(st_home.has_value());
  CHECK(st_home->caret_rect.x == doctest::Approx(0.0f));

  auto t_end = engine.dispatch_key_down(KeyEvent{"End"});
  auto st_end = find_last_input_state(t_end.batch, input_id);
  REQUIRE(st_end.has_value());
  CHECK(st_end->caret_rect.x > 10.0f);
  CHECK(st_end->caret_rect.y == doctest::Approx(st_home->caret_rect.y));

  // Ctrl+End moves to end of entire text, then Ctrl+Left word-jumps before "delta"
  REQUIRE(engine.dispatch_key_down(KeyEvent{"End", /*ctrl=*/true}).js.ok);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"ArrowLeft", /*ctrl=*/true}).js.ok);
  // Shift+Ctrl+Right selects "delta"
  auto t_sel_word =
      engine.dispatch_key_down(KeyEvent{"ArrowRight", /*ctrl=*/true, /*shift=*/true});
  auto st_sel = find_last_input_state(t_sel_word.batch, input_id);
  REQUIRE(st_sel.has_value());
  CHECK_FALSE(st_sel->selection_rects.empty());

  // 3. Ctrl+C copies "delta" to clipboard
  REQUIRE(engine.dispatch_key_down(KeyEvent{"c", /*ctrl=*/true}).js.ok);
  CHECK(engine.clipboard_text() == "delta");

  // 4. Ctrl+X cuts "delta" -> text becomes "alpha beta gamma "
  auto t_cut = engine.dispatch_key_down(KeyEvent{"x", /*ctrl=*/true});
  REQUIRE_MESSAGE(t_cut.js.ok, t_cut.js.error);
  CHECK(engine.clipboard_text() == "delta");
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma ");

  // 5. Ctrl+Z undoes cut -> restores "alpha beta gamma delta", Ctrl+Shift+Z redoes cut
  REQUIRE(engine.dispatch_key_down(KeyEvent{"z", /*ctrl=*/true}).js.ok);
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma delta");

  REQUIRE(engine.dispatch_key_down(KeyEvent{"z", /*ctrl=*/true, /*shift=*/true}).js.ok);
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma ");

  // 6. Ctrl+V pastes multi-byte UTF-8 + CRLF normalized to LF
  engine.set_clipboard_text("你好\r\n🚀");
  auto t_paste = engine.dispatch_key_down(KeyEvent{"v", /*ctrl=*/true});
  REQUIRE_MESSAGE(t_paste.js.ok, t_paste.js.error);
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma 你好\n🚀");

  // Backspace deletes whole 4-byte emoji 🚀 (not 1 byte!), then ArrowLeft + Backspace deletes '好'
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Backspace"}).js.ok);
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma 你好\n");

  REQUIRE(engine.dispatch_key_down(KeyEvent{"Backspace"}).js.ok);  // deletes '\n'
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma 你好");

  REQUIRE(engine.dispatch_key_down(KeyEvent{"Backspace"}).js.ok);  // deletes '好' (3 UTF-8 bytes)
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma 你");

  // Undo restores '好' cleanly
  REQUIRE(engine.dispatch_key_down(KeyEvent{"z", /*ctrl=*/true}).js.ok);
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma 你好");

  // Ctrl+Y also redoes
  REQUIRE(engine.dispatch_key_down(KeyEvent{"y", /*ctrl=*/true}).js.ok);
  CHECK(engine.core().input_text(input_id) == "alpha beta gamma 你");

  // 7. Pointer double-click selects a word ("alpha") and pointer drag selects across wrapped lines
  PointerEvent dbl_ev;
  dbl_ev.x = 18.0f;  // inside padding(8) + first word "alpha"
  dbl_ev.y = 16.0f;  // inside padding(8) + line 0
  dbl_ev.button = 0;
  auto t_dbl = engine.dispatch_pointer_down(input_id, dbl_ev, /*click_count=*/2);
  REQUIRE_MESSAGE(t_dbl.js.ok, t_dbl.js.error);
  auto st_dbl = find_last_input_state(t_dbl.batch, input_id);
  REQUIRE(st_dbl.has_value());
  CHECK_FALSE(st_dbl->selection_rects.empty());
  REQUIRE(engine.dispatch_key_down(KeyEvent{"c", /*ctrl=*/true}).js.ok);
  CHECK(engine.clipboard_text() == "alpha");

  // Pointer drag from top-left (line 0 start) down to line 1 end
  PointerEvent down_ev;
  down_ev.x = 8.0f;
  down_ev.y = 14.0f;
  down_ev.button = 0;
  REQUIRE(engine.dispatch_pointer_down(input_id, down_ev, 1).js.ok);

  PointerEvent move_ev;
  move_ev.x = 110.0f;
  move_ev.y = 42.0f;  // second visual line
  move_ev.button = -1;
  move_ev.buttons = 1;
  auto t_drag = engine.dispatch_pointer_move(input_id, move_ev);
  REQUIRE_MESSAGE(t_drag.js.ok, t_drag.js.error);
  auto st_drag = find_last_input_state(t_drag.batch, input_id);
  REQUIRE(st_drag.has_value());
  CHECK(st_drag->selection_rects.size() >= 2);

  PointerEvent up_ev = move_ev;
  up_ev.button = 0;
  up_ev.buttons = 0;
  REQUIRE(engine.dispatch_pointer_up(input_id, up_ev).js.ok);

  REQUIRE(engine.dispatch_key_down(KeyEvent{"c", /*ctrl=*/true}).js.ok);
  CHECK(engine.clipboard_text().starts_with("alpha "));
  CHECK(engine.clipboard_text().size() > 6);
}

TEST_CASE("HeadlessEngine + PangoTextEngine: CJK IME preedit/commit and ref.getCaretRect() viewport geometry") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, insert } from "cppsh:rt";

const text = signal("Hello !");
const rectJson = signal("");
const nonInputRect = signal("unset");
const changeCount = signal(0);

function App() {
  const inputRef = { current: null };
  const viewRef = { current: null };

  const root = element("view");
  prop(root, "style", { width: 320, paddingTop: 30, paddingLeft: 24 });
  prop(root, "ref", viewRef);

  const header = element("view");
  prop(header, "style", { height: 40 });
  append(root, header);

  const inp = element("input");
  prop(inp, "multiline", true);
  prop(inp, "maxHeight", 84);
  bindProp(inp, "value", () => text());
  prop(inp, "onChangeText", (v) => {
    text.set(v);
    changeCount.update((c) => c + 1);
  });
  prop(inp, "style", {
    width: 240,
    padding: 8,
    borderWidth: 2,
    borderColor: "#cccccc",
    fontSize: 16,
    lineHeight: 20,
  });
  prop(inp, "ref", inputRef);
  append(root, inp);

  const queryBtn = element("view");
  prop(queryBtn, "onPress", () => {
    const r = inputRef.current ? inputRef.current.getCaretRect() : null;
    rectJson.set(r ? `${r.x.toFixed(1)},${r.y.toFixed(1)},${r.width.toFixed(1)},${r.height.toFixed(1)}` : "null");
    const vr = viewRef.current ? viewRef.current.getCaretRect() : "missing";
    nonInputRect.set(vr === null ? "null" : "other");
  });
  append(root, queryBtn);

  const out = element("text");
  insert(out, () => `${rectJson()}|${nonInputRect()}|chg=${changeCount()}|txt=${text()}`);
  append(root, out);

  return root;
}

mount(App);
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{360.0f, 400.0f});

  auto init = engine.load_module(kBundle, "ime_caret.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId input_id = find_first_input_id(init.batch);
  NodeId query_btn = kInvalidNodeId;
  NodeId out_text = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) query_btn = m->id;
    }
    if (const auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      out_text = tl->id;
    }
  }
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(query_btn != kInvalidNodeId);
  REQUIRE(out_text != kInvalidNodeId);

  auto parse_rect = [](const std::string& status) -> Bounds {
    auto sep = status.find('|');
    std::string coords = status.substr(0, sep);
    Bounds b{};
    std::sscanf(coords.c_str(), "%f,%f,%f,%f", &b.x, &b.y, &b.width, &b.height);
    return b;
  };

  // Input sits at viewport origin (24, 70); border=2, padding=8 => text content origin = (34, 80).
  REQUIRE(engine.dispatch_focus(input_id).js.ok);

  // Move caret to start of "Hello !" -> x == 34.0, y == 80.0
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Home"}).js.ok);
  REQUIRE(engine.dispatch_press(query_btn).js.ok);
  auto status0 = engine.core().node_plain_text(out_text).value_or("");
  CHECK(status0.find("|null|chg=0|") != std::string::npos);
  Bounds r_start = parse_rect(status0);
  CHECK(r_start.x == doctest::Approx(34.0f).epsilon(0.5f));
  CHECK(r_start.y == doctest::Approx(80.0f).epsilon(0.5f));
  CHECK(r_start.width == doctest::Approx(2.0f));
  CHECK(r_start.height >= 16.0f);

  // Move caret before '!' (End then ArrowLeft), then start CJK IME preedit "nihao"
  REQUIRE(engine.dispatch_key_down(KeyEvent{"End"}).js.ok);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"ArrowLeft"}).js.ok);

  auto t_pre = engine.dispatch_ime_preedit(input_id, "nihao", 5);
  REQUIRE_MESSAGE(t_pre.js.ok, t_pre.js.error);
  auto st_pre = find_last_input_state(t_pre.batch, input_id);
  REQUIRE(st_pre.has_value());
  CHECK(st_pre->preedit == "nihao");
  REQUIRE(st_pre->text_layout != nullptr);
  bool saw_underlined_preedit_run = false;
  for (const auto& run : st_pre->text_layout->runs) {
    if (run.decoration == TextDecorationLine::Underline) {
      saw_underlined_preedit_run = true;
    }
  }
  CHECK(saw_underlined_preedit_run);
  // Preedit must NOT prematurely fire onChangeText
  CHECK(engine.core().node_plain_text(out_text)->find("|chg=0|") != std::string::npos);

  // Commit CJK text "你好" -> fires onChangeText with "Hello 你好!"
  auto t_commit = engine.dispatch_ime_commit(input_id, "你好");
  REQUIRE_MESSAGE(t_commit.js.ok, t_commit.js.error);
  auto st_commit = find_last_input_state(t_commit.batch, input_id);
  REQUIRE(st_commit.has_value());
  CHECK(st_commit->preedit.empty());
  CHECK(engine.core().input_text(input_id) == "Hello 你好!");
  CHECK(engine.core().node_plain_text(out_text)->find("|chg=1|txt=Hello 你好!") !=
        std::string::npos);

  // Caret moved right of "Hello 你好" -> x > start.x + 40, still on line 0 (y == 80)
  REQUIRE(engine.dispatch_press(query_btn).js.ok);
  Bounds r_after_cjk = parse_rect(engine.core().node_plain_text(out_text).value_or(""));
  CHECK(r_after_cjk.x > r_start.x + 40.0f);
  CHECK(r_after_cjk.y == doctest::Approx(80.0f).epsilon(0.5f));

  // Insert newline + text via Shift+Enter -> caret Y advances by ~1 line height
  REQUIRE(engine.dispatch_key_down(KeyEvent{"End"}).js.ok);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"Enter", false, /*shift=*/true}).js.ok);
  REQUIRE(engine.dispatch_key_down(KeyEvent{"@"}).js.ok);
  REQUIRE(engine.dispatch_press(query_btn).js.ok);
  Bounds r_line2 = parse_rect(engine.core().node_plain_text(out_text).value_or(""));
  CHECK(r_line2.y >= r_start.y + 18.0f);
  CHECK(r_line2.x > r_start.x + 5.0f);

  // Add enough lines to trigger internal vertical scrolling (> maxHeight 84)
  for (int i = 0; i < 6; ++i) {
    REQUIRE(engine.dispatch_key_down(KeyEvent{"Enter", false, /*shift=*/true}).js.ok);
    REQUIRE(engine.dispatch_key_down(KeyEvent{"x"}).js.ok);
  }
  REQUIRE(engine.dispatch_press(query_btn).js.ok);
  Bounds r_scrolled = parse_rect(engine.core().node_plain_text(out_text).value_or(""));
  // Viewport-relative caret Y must account for internal scroll_offset.y and remain inside visible box!
  CHECK(r_scrolled.y >= 80.0f - 0.5f);
  CHECK(r_scrolled.y + r_scrolled.height <= 70.0f + 84.0f - 10.0f + 1.0f);
}

TEST_CASE("Engine: dual-thread multiline Input editing, Shift+Enter, IME commit, and async clipboard paste") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, insert } from "cppsh:rt";

const val = signal("");

function App() {
  const root = element("view");
  prop(root, "style", { width: 300, padding: 10 });

  const inp = element("input");
  prop(inp, "multiline", true);
  prop(inp, "maxHeight", 100);
  bindProp(inp, "value", () => val());
  prop(inp, "onChangeText", (v) => val.set(v));
  prop(inp, "ref", (el) => el.focus());
  prop(inp, "style", { width: 240, padding: 8, fontSize: 16 });
  append(root, inp);

  const out = element("text");
  insert(out, () => val());
  append(root, out);
  return root;
}

mount(App);
)js";

  std::mutex mu;
  std::condition_variable cv;
  NodeId input_id = kInvalidNodeId;
  std::string latest_text;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
  cfg.clipboard.read_text = [](std::function<void(NativeAsyncResult)> done) {
    if (done) done(NativeAsyncResult::resolve(NativeValue("World")));
  };
  cfg.on_mount = [&](MountBatch b) {
    {
      std::lock_guard lock(mu);
      for (const auto& item : b.items) {
        if (const auto* cr = std::get_if<MountCreateView>(&item)) {
          if (cr->kind == ViewKind::Input) input_id = cr->id;
        }
        if (const auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout) latest_text = tl->layout->content.plain_text();
        }
      }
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
    engine.load_module(kBundle, "async_input.js");

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return input_id != kInvalidNodeId; }));
    }

    engine.dispatch_ime_commit(input_id, "你好");
    engine.dispatch_key_down(KeyEvent{"Enter", false, /*shift=*/true});
    engine.dispatch_key_down(KeyEvent{"v", /*ctrl=*/true});

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return latest_text == "你好\nWorld"; }));
    }
  }

  CHECK(errors.empty());
}

namespace {

class InputCountingTextEngine final : public TextEngine {
 public:
  explicit InputCountingTextEngine(std::shared_ptr<TextEngine> inner) : inner_(std::move(inner)) {}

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

  std::shared_ptr<const PreparedText> layout_with_metrics(const AttributedText& text,
                                                          Points width,
                                                          Points height) override {
    ++layout_with_metrics_calls;
    return inner_->layout_with_metrics(text, width, height);
  }

  std::shared_ptr<const PreparedText> recolor(const std::shared_ptr<const PreparedText>& prev,
                                              const AttributedText& text) override {
    ++recolor_calls;
    return inner_->recolor(prev, text);
  }

  void set_scale_factor(float scale) override { inner_->set_scale_factor(scale); }

  void reset_counts() noexcept {
    measure_calls = 0;
    layout_calls = 0;
    layout_with_metrics_calls = 0;
    recolor_calls = 0;
  }

  int measure_calls = 0;
  int layout_calls = 0;
  int layout_with_metrics_calls = 0;
  int recolor_calls = 0;

 private:
  std::shared_ptr<TextEngine> inner_;
};

}  // namespace

TEST_CASE("Input color-only style updates route through TextEngine::recolor() with zero Pango shapes & zero Yoga layouts") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const fg = signal("#111111");
const bg = signal("#ffffff");
const border = signal("#cccccc");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 200, padding: 12 });

  const inp = element("input");
  prop(inp, "multiline", true);
  prop(inp, "value", "Color recolor fast path test");
  bindProp(inp, "style", () => ({
    width: 260,
    fontSize: 16,
    padding: 8,
    color: fg(),
    backgroundColor: bg(),
    borderWidth: 1,
    borderColor: border(),
  }));
  append(root, inp);

  const btnFg = element("view");
  prop(btnFg, "onPress", () => fg.set("#ff0044"));
  append(root, btnFg);

  const btnBg = element("view");
  prop(btnBg, "onPress", () => {
    bg.set("#1e1e2e");
    border.set("#89b4fa");
  });
  append(root, btnBg);

  return root;
});
)js";

  auto counting = std::make_shared<InputCountingTextEngine>(
      std::make_shared<linux_platform::PangoTextEngine>());
  HeadlessEngine engine(counting, Size{320.0f, 200.0f});
  auto init = engine.load_module(kBundle, "input_recolor.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> btns;
  NodeId input_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Input) input_id = cr->id;
    }
    if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) btns.push_back(em->id);
    }
  }
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(btns.size() == 2);
  REQUIRE(counting->layout_with_metrics_calls >= 1);

  // 1. Text color-only update -> recolor() ONLY, zero Pango measure/layout, zero frame relayout
  counting->reset_counts();
  auto t_fg = engine.dispatch_press(btns[0]);
  REQUIRE_MESSAGE(t_fg.js.ok, t_fg.js.error);
  CHECK(counting->measure_calls == 0);
  CHECK(counting->layout_calls == 0);
  CHECK(counting->layout_with_metrics_calls == 0);
  CHECK(counting->recolor_calls == 1);

  bool saw_frame_fg = false;
  bool saw_state_fg = false;
  Color run_color{};
  for (const auto& item : t_fg.batch.items) {
    if (std::holds_alternative<MountSetFrame>(item)) saw_frame_fg = true;
    if (const auto* st = std::get_if<MountSetInputState>(&item)) {
      if (st->id == input_id && st->state.text_layout && !st->state.text_layout->runs.empty()) {
        saw_state_fg = true;
        run_color = st->state.text_layout->runs[0].color;
      }
    }
  }
  CHECK_FALSE(saw_frame_fg);
  REQUIRE(saw_state_fg);
  CHECK(run_color.r > 0.9f);
  CHECK(run_color.g < 0.05f);

  // 2. Background & border color-only update -> zero Pango measure/layout/recolor, zero frame relayout
  counting->reset_counts();
  auto t_bg = engine.dispatch_press(btns[1]);
  REQUIRE_MESSAGE(t_bg.js.ok, t_bg.js.error);
  CHECK(counting->measure_calls == 0);
  CHECK(counting->layout_calls == 0);
  CHECK(counting->layout_with_metrics_calls == 0);
  CHECK(counting->recolor_calls == 0);

  bool saw_frame_bg = false;
  bool saw_view_style_bg = false;
  for (const auto& item : t_bg.batch.items) {
    if (std::holds_alternative<MountSetFrame>(item)) saw_frame_bg = true;
    if (const auto* vs = std::get_if<MountSetViewStyle>(&item)) {
      if (vs->id == input_id) saw_view_style_bg = true;
    }
  }
  CHECK_FALSE(saw_frame_bg);
  CHECK(saw_view_style_bg);
}

TEST_CASE("Input multiline autoGrow={false} keeps fixed box height and scrolls internally") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const val = signal("Line 1");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 400, padding: 12, gap: 10 });

  const fixedExplicit = element("input");
  prop(fixedExplicit, "multiline", true);
  prop(fixedExplicit, "autoGrow", false);
  bindProp(fixedExplicit, "value", () => val());
  prop(fixedExplicit, "onChangeText", (v) => val.set(v));
  prop(fixedExplicit, "style", { width: 220, height: 64, padding: 8, fontSize: 16 });
  append(root, fixedExplicit);

  const fixedDefault = element("input");
  prop(fixedDefault, "multiline", true);
  prop(fixedDefault, "autoGrow", false);
  bindProp(fixedDefault, "value", () => val());
  prop(fixedDefault, "style", { width: 220, padding: 8, fontSize: 16 });
  append(root, fixedDefault);

  return root;
});
)js";

  HeadlessEngine engine(std::make_shared<linux_platform::PangoTextEngine>(), Size{320.0f, 400.0f});
  auto init = engine.load_module(kBundle, "input_no_autogrow.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> inputs;
  for (const auto& item : init.batch.items) {
    if (const auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Input) inputs.push_back(cr->id);
    }
  }
  REQUIRE(inputs.size() == 2);
  auto f0_before = engine.core().node_frame(inputs[0]);
  auto f1_before = engine.core().node_frame(inputs[1]);
  REQUIRE(f0_before.has_value());
  REQUIRE(f1_before.has_value());
  CHECK(f0_before->height == doctest::Approx(64.0f));

  // Focus first input and add 6 lines via Enter + text
  REQUIRE(engine.dispatch_focus(inputs[0]).js.ok);
  for (int i = 2; i <= 7; ++i) {
    REQUIRE(engine.dispatch_key_down(inputs[0], KeyEvent{"Enter", false, false, false, false}).js.ok);
    REQUIRE(engine.dispatch_key_down(inputs[0], KeyEvent{"X"}).js.ok);
  }

  auto f0_after = engine.core().node_frame(inputs[0]);
  auto f1_after = engine.core().node_frame(inputs[1]);
  REQUIRE(f0_after.has_value());
  REQUIRE(f1_after.has_value());
  CHECK(f0_after->height == doctest::Approx(64.0f));
  CHECK(f1_after->height == doctest::Approx(f1_before->height));
  // Internal scroll should have scrolled down to keep caret visible
  auto t_scroll = engine.dispatch_input_scroll(inputs[0], 0.0f, -20.0f);
  REQUIRE(t_scroll.js.ok);
}

TEST_CASE("Focused <Input> blurs on <Text selectable> selection and never swallows Ctrl+C without input selection") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, append } from "cppsh:rt";

const blurred = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 420, height: 240, padding: 16, gap: 12 });

  const inp = element("input");
  prop(inp, "value", "draft prompt");
  prop(inp, "style", { width: 260, height: 36, padding: 6, fontSize: 16 });
  prop(inp, "onBlur", () => blurred.set(true));
  append(root, inp);

  const txt = element("text");
  prop(txt, "selectable", true);
  prop(txt, "style", { fontSize: 16 });
  append(txt, text("Alpha Bravo Charlie"));
  append(root, txt);

  const status = element("text");
  prop(status, "style", { fontSize: 12 });
  append(status, () => (blurred() ? "blurred" : "focused"));
  append(root, status);

  return root;
});
)js";

  std::string copied_via_desktop;
  DesktopServices dsvc;
  dsvc.clipboard_write_text = [&](std::string s, std::function<void(DesktopVoidResult)> done) {
    copied_via_desktop = std::move(s);
    if (done) done(DesktopVoidResult::success());
  };

  HeadlessEngine::Options opts;
  opts.text_engine = std::make_shared<linux_platform::PangoTextEngine>();
  opts.initial_viewport = Size{420.0f, 240.0f};
  opts.desktop_services = dsvc;

  HeadlessEngine engine(std::move(opts));
  auto init = engine.load_module(kBundle, "input_text_copy.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId input_id = kInvalidNodeId;
  std::vector<NodeId> text_ids;
  for (const auto& item : init.batch.items) {
    if (const auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Input) input_id = cr->id;
      if (cr->kind == ViewKind::Text) text_ids.push_back(cr->id);
    }
  }
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(text_ids.size() == 2);
  NodeId sel_text_id = text_ids[0];
  NodeId status_text_id = text_ids[1];

  // Focus the <Input> (caret at end, no input selection)
  REQUIRE(engine.dispatch_focus(input_id).js.ok);
  REQUIRE(engine.js().focused_node() == input_id);

  // Double-click "Alpha" inside <Text selectable>
  auto orig = engine.core().node_viewport_origin(sel_text_id);
  REQUIRE(orig.has_value());
  PointerEvent dbl;
  dbl.x = 12.0f;
  dbl.y = 8.0f;
  dbl.client_x = orig->x + 12.0f;
  dbl.client_y = orig->y + 8.0f;
  dbl.button = 0;
  dbl.buttons = 1;
  dbl.click_count = 2;
  auto t_sel = engine.dispatch_pointer_down(sel_text_id, dbl, 2);
  REQUIRE_MESSAGE(t_sel.js.ok, t_sel.js.error);

  // Selecting <Text> must blur the <Input>
  CHECK(engine.js().focused_node() == kInvalidNodeId);
  CHECK(engine.core().node_plain_text(status_text_id) == "blurred");
  CHECK(engine.core().selected_text() == "Alpha");

  // Ctrl+C copies the <Text> selection
  REQUIRE(engine.dispatch_key_down(kInvalidNodeId, KeyEvent{"c", /*ctrl=*/true}).js.ok);
  CHECK(copied_via_desktop == "Alpha");

  // Even if <Input> is programmatically re-focused with NO selection while <Text> selection exists,
  // Ctrl+C must fall through to copy <Text> selection instead of being swallowed!
  copied_via_desktop.clear();
  REQUIRE(engine.dispatch_focus(input_id).js.ok);
  REQUIRE(engine.js().focused_node() == input_id);
  REQUIRE(engine.core().has_selection());
  REQUIRE(engine.dispatch_key_down(kInvalidNodeId, KeyEvent{"c", /*ctrl=*/true}).js.ok);
  CHECK(copied_via_desktop == "Alpha");
}

TEST_CASE("getCaretRect subtracts ancestor <Scroll> scroll offset") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, append, insert } from "cppsh:rt";

let inputEl = null;
const rectOut = signal("");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 220 });

  const sc = element("scroll");
  prop(sc, "style", { width: 320, height: 180 });
  prop(sc, "onScroll", () => {});

  const spacer = element("view");
  prop(spacer, "style", { width: 300, height: 200 });
  append(sc, spacer);

  const inp = element("input");
  prop(inp, "value", "scrolled");
  prop(inp, "style", { width: 240, height: 40, padding: 8, fontSize: 16 });
  prop(inp, "ref", (el) => { inputEl = el; });
  append(sc, inp);
  append(root, sc);

  const probe = element("view");
  prop(probe, "onPress", () => {
    const r = inputEl ? inputEl.getCaretRect() : null;
    rectOut.set(r ? `${Math.round(r.x)},${Math.round(r.y)}` : "null");
  });
  append(root, probe);

  const out = element("text");
  insert(out, () => rectOut());
  append(root, out);

  return root;
});
)js";

  HeadlessEngine engine(std::make_shared<linux_platform::PangoTextEngine>(), Size{320.0f, 220.0f});
  auto init = engine.load_module(kBundle, "caret_scroll.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId scroll_id = kInvalidNodeId;
  NodeId input_id = kInvalidNodeId;
  NodeId probe_id = kInvalidNodeId;
  NodeId out_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Scroll) scroll_id = cr->id;
      if (cr->kind == ViewKind::Input) input_id = cr->id;
      if (cr->kind == ViewKind::Text) out_id = cr->id;
    }
    if (const auto* em = std::get_if<MountSetEventMask>(&item)) {
      if (em->mask.has(EventMask::kPress)) probe_id = em->id;
    }
  }
  REQUIRE(scroll_id != kInvalidNodeId);
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(probe_id != kInvalidNodeId);
  REQUIRE(out_id != kInvalidNodeId);

  auto r_before = engine.core().node_caret_rect(input_id);
  REQUIRE(r_before.has_value());
  CHECK(r_before->y >= 200.0f);

  // Scroll down by 120px
  auto t_scr = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, 120.0f, 320.0f, 180.0f});
  REQUIRE_MESSAGE(t_scr.js.ok, t_scr.js.error);

  auto r_after = engine.core().node_caret_rect(input_id);
  REQUIRE(r_after.has_value());
  CHECK(r_after->y == doctest::Approx(r_before->y - 120.0f));

  // Verify JS ref.getCaretRect() reports the exact scrolled coordinate
  REQUIRE(engine.dispatch_press(probe_id).js.ok);
  std::string expected_y = std::to_string(static_cast<int>(std::lround(r_after->y)));
  auto reported = engine.core().node_plain_text(out_id);
  REQUIRE(reported.has_value());
  CHECK(reported->ends_with("," + expected_y));
}

TEST_CASE("HeadlessEngine Ctrl+V reads paste text from DesktopServices::clipboard_read_text") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, insert } from "cppsh:rt";

const val = signal("Hi ");

mount(() => {
  const root = element("view");
  const inp = element("input");
  bindProp(inp, "value", () => val());
  prop(inp, "onChangeText", (v) => val.set(v));
  prop(inp, "style", { width: 200, height: 36 });
  append(root, inp);

  const out = element("text");
  insert(out, () => val());
  append(root, out);
  return root;
});
)js";

  int read_calls = 0;
  DesktopServices dsvc;
  dsvc.clipboard_read_text = [&](std::function<void(DesktopStringResult)> done) {
    ++read_calls;
    if (done) done(DesktopStringResult::ok_value("DesktopClipboard"));
  };

  HeadlessEngine::Options opts;
  opts.desktop_services = dsvc;
  HeadlessEngine engine(std::move(opts));
  auto init = engine.load_module(kBundle, "headless_paste.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId input_id = kInvalidNodeId;
  NodeId out_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (const auto* cr = std::get_if<MountCreateView>(&item)) {
      if (cr->kind == ViewKind::Input) input_id = cr->id;
      if (cr->kind == ViewKind::Text) out_id = cr->id;
    }
  }
  REQUIRE(input_id != kInvalidNodeId);
  REQUIRE(out_id != kInvalidNodeId);

  REQUIRE(engine.dispatch_focus(input_id).js.ok);
  auto t_paste = engine.dispatch_key_down(input_id, KeyEvent{"v", /*ctrl=*/true});
  REQUIRE_MESSAGE(t_paste.js.ok, t_paste.js.error);
  CHECK(read_calls == 1);
  CHECK(engine.core().node_plain_text(out_id) == "Hi DesktopClipboard");
}
