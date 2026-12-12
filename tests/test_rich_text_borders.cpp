#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>

using namespace cppsh;

TEST_CASE("RichTextBorders: per-side border widths, colors, and per-corner radii") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const active = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1 });

  // Specific side/corner overrides shorthand regardless of JS key order.
  const box = element("view");
  prop(box, "onPress", () => active.update((v) => !v));
  bindProp(box, "style", () => ({
    width: 200,
    height: 100,
    borderTopWidth: 4,
    borderBottomWidth: 2,
    borderWidth: 1,
    borderLeftColor: active() ? "#00ff00" : "#ff0000",
    borderColor: "#112233",
    borderTopLeftRadius: active() ? 16 : 8,
    borderBottomRightRadius: 12,
    borderRadius: 4,
  }));

  const inner = element("view");
  prop(inner, "style", { flex: 1 });
  append(box, inner);
  append(root, box);
  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{400.0f, 300.0f});

  auto init = engine.load_module(kBundle, "borders.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId box_id = kInvalidNodeId;
  NodeId inner_id = kInvalidNodeId;
  std::optional<ViewStyle> box_style;

  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) box_id = m->id;
    }
  }
  REQUIRE(box_id != kInvalidNodeId);

  for (const auto& item : init.batch.items) {
    if (auto* ins = std::get_if<MountInsertView>(&item)) {
      if (ins->parent == box_id) inner_id = ins->child;
    }
    if (auto* vs = std::get_if<MountSetViewStyle>(&item)) {
      if (vs->id == box_id) box_style = vs->style;
    }
  }

  REQUIRE(inner_id != kInvalidNodeId);
  REQUIRE(box_style.has_value());

  // Specificity: borderTopWidth=4, borderBottomWidth=2 override borderWidth=1 (right/left=1)
  CHECK(box_style->border_widths.top == doctest::Approx(4.0f));
  CHECK(box_style->border_widths.right == doctest::Approx(1.0f));
  CHECK(box_style->border_widths.bottom == doctest::Approx(2.0f));
  CHECK(box_style->border_widths.left == doctest::Approx(1.0f));

  // Specificity: borderLeftColor=#ff0000 overrides borderColor=#112233
  auto base_color = *Color::parse("#112233");
  auto red = *Color::parse("#ff0000");
  auto green = *Color::parse("#00ff00");
  CHECK(box_style->border_colors.top == base_color);
  CHECK(box_style->border_colors.right == base_color);
  CHECK(box_style->border_colors.bottom == base_color);
  CHECK(box_style->border_colors.left == red);

  // Specificity: TL=8, BR=12 override borderRadius=4 (TR=4, BL=4)
  CHECK(box_style->border_radii.top_left == doctest::Approx(8.0f));
  CHECK(box_style->border_radii.top_right == doctest::Approx(4.0f));
  CHECK(box_style->border_radii.bottom_right == doctest::Approx(12.0f));
  CHECK(box_style->border_radii.bottom_left == doctest::Approx(4.0f));

  // Yoga layout must inset the inner child by exact per-side border widths!
  auto inner_frame = engine.core().node_frame(inner_id);
  REQUIRE(inner_frame.has_value());
  CHECK(inner_frame->x == doctest::Approx(1.0f));           // borderLeftWidth = 1
  CHECK(inner_frame->y == doctest::Approx(4.0f));           // borderTopWidth = 4
  CHECK(inner_frame->width == doctest::Approx(198.0f));     // 200 - 1 - 1
  CHECK(inner_frame->height == doctest::Approx(94.0f));     // 100 - 4 - 2

  // Toggle borderLeftColor + borderTopLeftRadius -> visual-only update: ZERO MountSetFrame!
  auto turn = engine.dispatch_press(box_id);
  REQUIRE_MESSAGE(turn.js.ok, turn.js.error);

  int frame_updates = 0;
  std::optional<ViewStyle> updated_style;
  for (const auto& item : turn.batch.items) {
    if (std::holds_alternative<MountSetFrame>(item)) ++frame_updates;
    if (auto* vs = std::get_if<MountSetViewStyle>(&item)) {
      if (vs->id == box_id) updated_style = vs->style;
    }
  }
  CHECK(frame_updates == 0);
  REQUIRE(updated_style.has_value());
  CHECK(updated_style->border_colors.left == green);
  CHECK(updated_style->border_radii.top_left == doctest::Approx(16.0f));
  CHECK(updated_style->border_radii.bottom_right == doctest::Approx(12.0f));
}

TEST_CASE("RichTextBorders: nested Text/Span flattening, inline styling, and inheritance") {
  constexpr const char* kBundle = R"js(
import { mount, Span } from "cppsh";
import { element, text, prop, append, component } from "cppsh:rt";

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, padding: 8 });

  // Outer <Text> sets base fontSize, color, fontStyle, letterSpacing, and box backgroundColor
  const t = element("text");
  prop(t, "style", {
    fontSize: 15,
    color: "#1f2328",
    backgroundColor: "#f6f8fa",
    letterSpacing: 0.5,
  });

  append(t, text("Plain "));

  // Inline <Span> with background highlight, italic, underline, custom letterSpacing
  const highlight = component(Span, {
    style: {
      backgroundColor: "#fff8c5",
      fontStyle: "italic",
      textDecorationLine: "underline",
      letterSpacing: 2.0,
    },
    children: [
      text("code "),
      // Nested inline <Span> inherits highlight bg + italic + letterSpacing, overrides decoration & color
      component(Span, {
        style: {
          color: "#cf222e",
          textDecorationLine: "line-through",
          fontWeight: "bold",
        },
        children: text("diff"),
      }),
    ],
  });
  append(t, highlight);

  // Another <Text> with wide letterSpacing vs tight letterSpacing to verify Pango shaping metrics
  const tight = element("text");
  prop(tight, "style", { fontSize: 16, letterSpacing: 0, alignSelf: "flex-start" });
  append(tight, text("SPACING TEST"));

  const wide = element("text");
  prop(wide, "style", { fontSize: 16, letterSpacing: 6, alignSelf: "flex-start" });
  append(wide, text("SPACING TEST"));

  append(root, t);
  append(root, tight);
  append(root, wide);
  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{480.0f, 320.0f});

  auto init = engine.load_module(kBundle, "rich_inline.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  int text_views_created = 0;
  std::shared_ptr<const PreparedText> rich_layout;
  NodeId tight_id = kInvalidNodeId;
  NodeId wide_id = kInvalidNodeId;

  for (const auto& item : init.batch.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      if (c->kind == ViewKind::Text) ++text_views_created;
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (!tl->layout) continue;
      const auto plain = tl->layout->content.plain_text();
      if (plain == "Plain code diff") {
        rich_layout = tl->layout;
      } else if (plain == "SPACING TEST") {
        if (tight_id == kInvalidNodeId) tight_id = tl->id;
        else wide_id = tl->id;
      }
    }
  }

  // Nested <Span> elements flatten into a single native ViewKind::Text!
  CHECK(text_views_created == 3);
  REQUIRE(rich_layout != nullptr);
  REQUIRE(rich_layout->content.spans.size() == 3);

  const auto& s0 = rich_layout->content.spans[0];
  const auto& s1 = rich_layout->content.spans[1];
  const auto& s2 = rich_layout->content.spans[2];

  // Span 0: outer text (outer box backgroundColor must NOT leak into inline span highlight)
  CHECK(s0.text == "Plain ");
  CHECK(s0.style.font_size == doctest::Approx(15.0f));
  CHECK(s0.style.font_style == FontStyle::Normal);
  CHECK(s0.style.text_decoration_line == TextDecorationLine::None);
  CHECK(s0.style.letter_spacing == doctest::Approx(0.5f));
  CHECK(s0.style.background_color.is_transparent());

  // Span 1: highlighted italic underlined span
  auto yellow = *Color::parse("#fff8c5");
  auto dark = *Color::parse("#1f2328");
  auto red = *Color::parse("#cf222e");
  CHECK(s1.text == "code ");
  CHECK(s1.style.font_size == doctest::Approx(15.0f));
  CHECK(s1.style.color == dark);
  CHECK(s1.style.background_color == yellow);
  CHECK(s1.style.font_style == FontStyle::Italic);
  CHECK(s1.style.text_decoration_line == TextDecorationLine::Underline);
  CHECK(s1.style.letter_spacing == doctest::Approx(2.0f));

  // Span 2: nested span inherits highlight bg, italic, letterSpacing, fontSize; overrides color, weight, decoration
  CHECK(s2.text == "diff");
  CHECK(s2.style.font_size == doctest::Approx(15.0f));
  CHECK(s2.style.color == red);
  CHECK(s2.style.background_color == yellow);
  CHECK(s2.style.font_style == FontStyle::Italic);
  CHECK(s2.style.font_weight == FontWeight::Bold);
  CHECK(s2.style.text_decoration_line == TextDecorationLine::LineThrough);
  CHECK(s2.style.letter_spacing == doctest::Approx(2.0f));

  // Shaped GlyphRuns carry visual decoration, highlight bg, positive width/line_height, and italic font face
  CHECK(rich_layout->has_shaped_runs);
  REQUIRE_FALSE(rich_layout->runs.empty());

  bool saw_s1_run = false;
  bool saw_s2_run = false;
  for (const auto& run : rich_layout->runs) {
    CHECK(run.width > 0.0f);
    CHECK(run.line_height > 0.0f);
    if (run.span_index == 1) {
      saw_s1_run = true;
      CHECK(run.background_color == yellow);
      CHECK(run.decoration == TextDecorationLine::Underline);
      CHECK(run.underline_thickness >= 1.0f);
      CHECK(run.font_desc.find("Italic") != std::string::npos);
    } else if (run.span_index == 2) {
      saw_s2_run = true;
      CHECK(run.background_color == yellow);
      CHECK(run.decoration == TextDecorationLine::LineThrough);
      CHECK(run.strikethrough_thickness >= 1.0f);
      CHECK(run.color == red);
    }
  }
  CHECK(saw_s1_run);
  CHECK(saw_s2_run);

  // Positive letterSpacing measurably widens Pango layout!
  REQUIRE(tight_id != kInvalidNodeId);
  REQUIRE(wide_id != kInvalidNodeId);
  auto tight_frame = engine.core().node_frame(tight_id);
  auto wide_frame = engine.core().node_frame(wide_id);
  REQUIRE(tight_frame.has_value());
  REQUIRE(wide_frame.has_value());
  CHECK(wide_frame->width > tight_frame->width + 40.0f);
}

namespace {

// Counting TextEngine decorator wrapping real PangoTextEngine to observe exact measure/layout/recolor calls.
class CountingTextEngine final : public TextEngine {
 public:
  explicit CountingTextEngine(std::shared_ptr<TextEngine> inner) : inner_(std::move(inner)) {}

  int measure_calls = 0;
  int layout_calls = 0;
  int recolor_calls = 0;

  [[nodiscard]] Size measure(const AttributedText& text, Points max_width) override {
    ++measure_calls;
    return inner_->measure(text, max_width);
  }

  [[nodiscard]] std::shared_ptr<const PreparedText> layout(const AttributedText& text,
                                                           Points width,
                                                           Points height) override {
    ++layout_calls;
    return inner_->layout(text, width, height);
  }

  [[nodiscard]] std::shared_ptr<const PreparedText> recolor(
      const std::shared_ptr<const PreparedText>& prev,
      const AttributedText& text) override {
    ++recolor_calls;
    return inner_->recolor(prev, text);
  }

  void set_scale_factor(float scale) override { inner_->set_scale_factor(scale); }

 private:
  std::shared_ptr<TextEngine> inner_;
};

}  // namespace

TEST_CASE("RichTextBorders: inline highlight and textDecorationLine bypass Yoga and Pango shaping") {
  constexpr const char* kBundle = R"js(
import { mount, signal, Span } from "cppsh";
import { element, text, prop, bindProp, append } from "cppsh:rt";

const highlighted = signal(false);
const italic = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, alignItems: "flex-start" });

  const t = element("text");
  prop(t, "style", { fontSize: 16, color: "#1f2328" });
  append(t, text("Status: "));

  const badge = element("span");
  bindProp(badge, "style", () => ({
    color: highlighted() ? "#9a6700" : "#1f2328",
    backgroundColor: highlighted() ? "#fff8c5" : "transparent",
    textDecorationLine: highlighted() ? "underline line-through" : "none",
    fontStyle: italic() ? "italic" : "normal",
  }));
  append(badge, text("ACTIVE"));
  append(t, badge);
  append(root, t);

  const toggleVisual = element("view");
  prop(toggleVisual, "onPress", () => highlighted.update((v) => !v));
  prop(toggleVisual, "style", { width: 40, height: 20 });
  append(root, toggleVisual);

  const toggleMetric = element("view");
  prop(toggleMetric, "onPress", () => italic.update((v) => !v));
  prop(toggleMetric, "style", { width: 40, height: 20 });
  append(root, toggleMetric);

  return root;
});
)js";

  auto counting = std::make_shared<CountingTextEngine>(
      std::make_shared<linux_platform::PangoTextEngine>());
  HeadlessEngine engine(counting, Size{400.0f, 300.0f});

  auto init = engine.load_module(kBundle, "recolor_fast_path.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId visual_btn = kInvalidNodeId;
  NodeId metric_btn = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) {
        if (visual_btn == kInvalidNodeId) visual_btn = m->id;
        else metric_btn = m->id;
      }
    }
  }
  REQUIRE(visual_btn != kInvalidNodeId);
  REQUIRE(metric_btn != kInvalidNodeId);

  int base_measures = counting->measure_calls;
  int base_layouts = counting->layout_calls;
  int base_recolors = counting->recolor_calls;

  // Toggle inline backgroundColor + textDecorationLine + color -> ZERO measure, ZERO layout, ZERO MountSetFrame!
  auto turn1 = engine.dispatch_press(visual_btn);
  REQUIRE_MESSAGE(turn1.js.ok, turn1.js.error);

  CHECK(counting->measure_calls == base_measures);
  CHECK(counting->layout_calls == base_layouts);
  CHECK(counting->recolor_calls == base_recolors + 1);

  int frame_items = 0;
  std::shared_ptr<const PreparedText> recolored;
  for (const auto& item : turn1.batch.items) {
    if (std::holds_alternative<MountSetFrame>(item)) ++frame_items;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) recolored = tl->layout;
  }
  CHECK(frame_items == 0);
  REQUIRE(recolored != nullptr);

  auto yellow = *Color::parse("#fff8c5");
  auto amber = *Color::parse("#9a6700");
  bool saw_badge_run = false;
  for (const auto& run : recolored->runs) {
    if (run.span_index == 1) {
      saw_badge_run = true;
      CHECK(run.color == amber);
      CHECK(run.background_color == yellow);
      CHECK(run.decoration == TextDecorationLine::UnderlineLineThrough);
    }
  }
  CHECK(saw_badge_run);

  // Toggle fontStyle to italic -> metric-affecting, MUST re-measure & re-shape!
  auto turn2 = engine.dispatch_press(metric_btn);
  REQUIRE_MESSAGE(turn2.js.ok, turn2.js.error);
  CHECK(counting->measure_calls > base_measures);
  CHECK(counting->layout_calls == base_layouts + 1);

  std::shared_ptr<const PreparedText> reshaped;
  for (const auto& item : turn2.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) reshaped = tl->layout;
  }
  REQUIRE(reshaped != nullptr);
  bool saw_italic_run = false;
  for (const auto& run : reshaped->runs) {
    if (run.span_index == 1 && run.font_desc.find("Italic") != std::string::npos) {
      saw_italic_run = true;
    }
  }
  CHECK(saw_italic_run);
}

TEST_CASE("RichTextBorders: Text numberOfLines and ellipsizeMode (tail/middle/start/clip)") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, bindProp, append } from "cppsh:rt";

const maxLines = signal(1);
const longCopy =
    "Agentic Development Environment thread title that is deliberately very long so it wraps across multiple lines inside a narrow sidebar column";

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 160, padding: 0, gap: 4 });

  // 0: unclamped reference
  const unclamped = element("text");
  prop(unclamped, "style", { fontSize: 14 });
  append(unclamped, text(longCopy));
  append(root, unclamped);

  // 1: tail ellipsis (reactive numberOfLines)
  const tailText = element("text");
  prop(tailText, "style", { fontSize: 14 });
  bindProp(tailText, "numberOfLines", () => maxLines());
  prop(tailText, "ellipsizeMode", "tail");
  append(tailText, text(longCopy));
  append(root, tailText);

  // 2: middle ellipsis (1 line)
  const middleText = element("text");
  prop(middleText, "style", { fontSize: 14 });
  prop(middleText, "numberOfLines", 1);
  prop(middleText, "ellipsizeMode", "middle");
  append(middleText, text(longCopy));
  append(root, middleText);

  // 3: start ellipsis (1 line)
  const startText = element("text");
  prop(startText, "style", { fontSize: 14 });
  prop(startText, "numberOfLines", 1);
  prop(startText, "ellipsizeMode", "start");
  append(startText, text(longCopy));
  append(root, startText);

  // 4: clip mode (2 lines, no ellipsis)
  const clipText = element("text");
  prop(clipText, "style", { fontSize: 14 });
  prop(clipText, "numberOfLines", 2);
  prop(clipText, "ellipsizeMode", "clip");
  append(clipText, text(longCopy));
  append(root, clipText);

  // 5: explicit multi-paragraph newlines clamped to 2 lines
  const multiPara = element("text");
  prop(multiPara, "style", { fontSize: 14 });
  prop(multiPara, "numberOfLines", 2);
  prop(multiPara, "ellipsizeMode", "tail");
  append(multiPara, text("Line one\nLine two\nLine three\nLine four"));
  append(root, multiPara);

  const expandBtn = element("view");
  prop(expandBtn, "onPress", () => maxLines.set(3));
  prop(expandBtn, "style", { width: 40, height: 20 });
  append(root, expandBtn);

  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{200.0f, 600.0f});

  auto init = engine.load_module(kBundle, "clamping.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> text_ids;
  std::unordered_map<NodeId, std::shared_ptr<const PreparedText>> layouts;
  NodeId expand_btn = kInvalidNodeId;

  for (const auto& item : init.batch.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      if (c->kind == ViewKind::Text) text_ids.push_back(c->id);
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      layouts[tl->id] = tl->layout;
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) expand_btn = m->id;
    }
  }

  REQUIRE(text_ids.size() == 6);
  REQUIRE(expand_btn != kInvalidNodeId);

  NodeId unclamped_id = text_ids[0];
  NodeId tail_id = text_ids[1];
  NodeId middle_id = text_ids[2];
  NodeId start_id = text_ids[3];
  NodeId clip_id = text_ids[4];
  NodeId multipara_id = text_ids[5];

  auto f_unclamped = engine.core().node_frame(unclamped_id);
  auto f_tail = engine.core().node_frame(tail_id);
  auto f_middle = engine.core().node_frame(middle_id);
  auto f_start = engine.core().node_frame(start_id);
  auto f_clip = engine.core().node_frame(clip_id);
  auto f_multipara = engine.core().node_frame(multipara_id);
  REQUIRE(f_unclamped.has_value());
  REQUIRE(f_tail.has_value());
  REQUIRE(f_middle.has_value());
  REQUIRE(f_start.has_value());
  REQUIRE(f_clip.has_value());
  REQUIRE(f_multipara.has_value());

  auto l_unclamped = layouts[unclamped_id];
  auto l_tail = layouts[tail_id];
  auto l_middle = layouts[middle_id];
  auto l_start = layouts[start_id];
  auto l_clip = layouts[clip_id];
  auto l_multipara = layouts[multipara_id];
  REQUIRE(l_unclamped != nullptr);
  REQUIRE(l_tail != nullptr);
  REQUIRE(l_middle != nullptr);
  REQUIRE(l_start != nullptr);
  REQUIRE(l_clip != nullptr);
  REQUIRE(l_multipara != nullptr);

  // Unclamped wraps to many lines; 1-line clamped texts have single-line height and line_count == 1
  CHECK(l_unclamped->line_count >= 4);
  CHECK_FALSE(l_unclamped->is_truncated);

  CHECK(l_tail->content.number_of_lines == 1);
  CHECK(l_tail->content.ellipsize_mode == EllipsizeMode::Tail);
  CHECK(l_tail->line_count == 1);
  CHECK(l_tail->is_truncated);
  CHECK(f_tail->height < f_unclamped->height * 0.4f);

  CHECK(l_middle->content.ellipsize_mode == EllipsizeMode::Middle);
  CHECK(l_middle->line_count == 1);
  CHECK(l_middle->is_truncated);
  CHECK(f_middle->height == doctest::Approx(f_tail->height).epsilon(1.5f));

  CHECK(l_start->content.ellipsize_mode == EllipsizeMode::Start);
  CHECK(l_start->line_count == 1);
  CHECK(l_start->is_truncated);
  CHECK(f_start->height == doctest::Approx(f_tail->height).epsilon(1.5f));

  // Tail, middle, and start produce distinct glyph sequences!
  CHECK(l_tail->runs != l_middle->runs);
  CHECK(l_tail->runs != l_start->runs);
  CHECK(l_middle->runs != l_start->runs);

  // Clip mode clamps to 2 lines (taller than 1-line tail, shorter than unclamped)
  CHECK(l_clip->content.number_of_lines == 2);
  CHECK(l_clip->content.ellipsize_mode == EllipsizeMode::Clip);
  CHECK(l_clip->line_count == 2);
  CHECK(l_clip->is_truncated);
  CHECK(f_clip->height > f_tail->height * 1.5f);
  CHECK(f_clip->height < f_unclamped->height);

  // Multi-paragraph explicit newlines clamped to 2 lines
  CHECK(l_multipara->line_count == 2);
  CHECK(l_multipara->is_truncated);
  CHECK(f_multipara->height == doctest::Approx(f_clip->height).epsilon(2.0f));

  // Reactive update: expand tailText from 1 line -> 3 lines
  auto turn = engine.dispatch_press(expand_btn);
  REQUIRE_MESSAGE(turn.js.ok, turn.js.error);
  auto f_tail_expanded = engine.core().node_frame(tail_id);
  REQUIRE(f_tail_expanded.has_value());
  CHECK(f_tail_expanded->height > f_tail->height * 2.2f);

  std::shared_ptr<const PreparedText> l_tail_expanded;
  for (const auto& item : turn.batch.items) {
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->id == tail_id) l_tail_expanded = tl->layout;
    }
  }
  REQUIRE(l_tail_expanded != nullptr);
  CHECK(l_tail_expanded->content.number_of_lines == 3);
  CHECK(l_tail_expanded->line_count == 3);
  CHECK(l_tail_expanded->is_truncated);
}

TEST_CASE("RichTextBorders: template-hoisted Text/Span clones flatten cleanly") {
  // Matches exact output emitted by tools/compiler/compile.ts for static <Span> and <Text><Span>
  constexpr const char* kBundle = R"js(
import * as __cppsh_rt from "cppsh:rt";
import { mount } from "cppsh";

const _tmplSpan = __cppsh_rt.template([
  "text",
  { backgroundColor: "#fff8c5", fontStyle: "italic", textDecorationLine: "underline" },
  "world"
]);
const _tmplNested = __cppsh_rt.template([
  "text",
  { fontSize: 13 },
  "Static ",
  ["text", { backgroundColor: "#dafbe1", fontWeight: "bold" }, "hoisted"]
]);

mount(() => {
  const root = __cppsh_rt.element("view");
  __cppsh_rt.prop(root, "style", { flex: 1 });

  const t1 = __cppsh_rt.element("text");
  __cppsh_rt.prop(t1, "style", { fontSize: 14 });
  __cppsh_rt.append(t1, __cppsh_rt.text("Hello "));
  __cppsh_rt.append(t1, __cppsh_rt.clone(_tmplSpan));
  __cppsh_rt.append(root, t1);

  __cppsh_rt.append(root, __cppsh_rt.clone(_tmplNested));
  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{400.0f, 300.0f});

  auto init = engine.load_module(kBundle, "hoisted_span.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  int text_views = 0;
  std::shared_ptr<const PreparedText> t1_layout;
  std::shared_ptr<const PreparedText> t2_layout;
  for (const auto& item : init.batch.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      if (c->kind == ViewKind::Text) ++text_views;
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (!tl->layout) continue;
      if (tl->layout->content.plain_text() == "Hello world") t1_layout = tl->layout;
      if (tl->layout->content.plain_text() == "Static hoisted") t2_layout = tl->layout;
    }
  }

  // Only 2 root native Text views created (both cloned inline spans flattened!)
  CHECK(text_views == 2);
  REQUIRE(t1_layout != nullptr);
  REQUIRE(t2_layout != nullptr);
  REQUIRE(t1_layout->content.spans.size() == 2);
  CHECK(t1_layout->content.spans[1].style.font_style == FontStyle::Italic);
  CHECK(t1_layout->content.spans[1].style.text_decoration_line == TextDecorationLine::Underline);
  CHECK(t1_layout->content.spans[1].style.background_color == *Color::parse("#fff8c5"));

  REQUIRE(t2_layout->content.spans.size() == 2);
  CHECK(t2_layout->content.spans[1].style.font_weight == FontWeight::Bold);
  CHECK(t2_layout->content.spans[1].style.background_color == *Color::parse("#dafbe1"));
}
