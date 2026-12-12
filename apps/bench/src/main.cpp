#include "cppsh/core/animation.hpp"
#include "cppsh/core/reactive.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <numeric>
#include <string>
#include <vector>

using namespace cppsh;
using Clock = std::chrono::steady_clock;

namespace {

double elapsed_us(Clock::time_point a, Clock::time_point b) {
  return std::chrono::duration<double, std::micro>(b - a).count();
}

void print_stats(const char* name, std::vector<double>& samples_us, const char* extra = "") {
  std::sort(samples_us.begin(), samples_us.end());
  double sum = std::accumulate(samples_us.begin(), samples_us.end(), 0.0);
  double avg = sum / static_cast<double>(samples_us.size());
  double p50 = samples_us[samples_us.size() / 2];
  double p95 = samples_us[static_cast<size_t>(static_cast<double>(samples_us.size()) * 0.95)];
  std::printf("%-46s avg=%7.1f us  p50=%7.1f us  p95=%7.1f us  %s\n", name, avg, p50, p95, extra);
}

void bench_reactive_diamond() {
  ReactiveGraph g;
  int a = 0, b = 0, c = 0, sink = 0;
  SignalId sa{};
  ComputationId mb{}, mc{};

  g.create_root([&](OwnerId) {
    sa = g.create_signal();
    mb = g.create_memo([&]() {
      g.track_signal(sa);
      int next = a * 2;
      bool chg = next != b;
      b = next;
      return chg;
    });
    mc = g.create_memo([&]() {
      g.track_signal(sa);
      int next = a * 3;
      bool chg = next != c;
      c = next;
      return chg;
    });
    g.create_effect([&]() {
      g.track_memo(mb);
      g.track_memo(mc);
      sink = b + c;
    });
  });

  constexpr int kIters = 10000;
  auto t0 = Clock::now();
  for (int i = 1; i <= kIters; ++i) {
    a = i;
    g.notify_signal(sa);
  }
  auto t1 = Clock::now();
  double us_per_op = elapsed_us(t0, t1) / static_cast<double>(kIters);
  std::printf("%-46s avg=%7.3f us/update  (10k iters, sink=%d)\n",
              "1. ReactiveGraph diamond update",
              us_per_op,
              sink);
}

constexpr const char* kCounterJs = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, bindProp, append, insert, template, clone } from "cppsh:rt";

const btnLabel = template(["text", { fontSize: 16, fontWeight: "bold", color: "#ffffff" }, "+1"]);
const count = signal(0);
const themeDark = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, padding: 24, gap: 16 });

  const t = element("text");
  bindProp(t, "style", () => ({ fontSize: 48, color: count() % 2 === 0 ? "#1f2328" : "#cf222e" }));
  insert(t, () => "Count: " + count());
  append(root, t);

  const colorBox = element("text");
  bindProp(colorBox, "style", () => ({ fontSize: 16, color: themeDark() ? "#ffffff" : "#24292f" }));
  append(colorBox, text("Theme label"));
  append(root, colorBox);

  const btn = element("view");
  prop(btn, "onPress", () => count.update((c) => c + 1));
  prop(btn, "style", { height: 44, backgroundColor: "#1f883d" });
  append(btn, clone(btnLabel));
  append(root, btn);

  const themeBtn = element("view");
  prop(themeBtn, "onPress", () => themeDark.update((d) => !d));
  prop(themeBtn, "style", { height: 36, backgroundColor: "#0969da" });
  append(root, themeBtn);

  return root;
});
)js";

void bench_counter(std::shared_ptr<linux_platform::PangoTextEngine> warm_pango) {
  auto bc = JsRuntime::compile_bytecode(kCounterJs, "bench_counter.js");
  std::string bc_str(reinterpret_cast<const char*>(bc.bytes.data()), bc.bytes.size());

  // 2a. Counter headless (FallbackTextEngine, matches nsh headless test engine)
  {
    HeadlessEngine engine(nullptr, Size{480.0f, 640.0f});
    auto t0 = Clock::now();
    auto init = engine.load_module(kCounterJs, "bench_counter.js");
    auto t1 = Clock::now();
    std::printf("%-46s %7.1f us  (mount_items=%zu)\n",
                "2a. Counter first commit (headless, JS src)",
                elapsed_us(t0, t1),
                init.batch.items.size());

    HeadlessEngine engine_bc(nullptr, Size{480.0f, 640.0f});
    auto b0 = Clock::now();
    auto init_bc = engine_bc.load_module(bc_str, "bench_counter.qjsb");
    auto b1 = Clock::now();
    std::printf("%-46s %7.1f us  (mount_items=%zu)\n",
                "2b. Counter first commit (headless, QJSB)",
                elapsed_us(b0, b1),
                init_bc.batch.items.size());

    NodeId btn_id = kInvalidNodeId;
    NodeId theme_btn_id = kInvalidNodeId;
    for (const auto& item : init.batch.items) {
      if (auto* m = std::get_if<MountSetEventMask>(&item)) {
        if (m->mask.has(EventMask::kPress)) {
          if (btn_id == kInvalidNodeId) btn_id = m->id;
          else theme_btn_id = m->id;
        }
      }
    }

    std::vector<double> samples;
    samples.reserve(200);
    for (int i = 0; i < 200; ++i) {
      auto s0 = Clock::now();
      auto turn = engine.dispatch_press(btn_id);
      auto s1 = Clock::now();
      (void)turn;
      samples.push_back(elapsed_us(s0, s1));
    }
    print_stats("3a. Counter tap (headless, 200x)", samples, "(text+color)");

    std::vector<double> color_samples;
    color_samples.reserve(200);
    for (int i = 0; i < 200; ++i) {
      auto s0 = Clock::now();
      auto turn = engine.dispatch_press(theme_btn_id);
      auto s1 = Clock::now();
      (void)turn;
      color_samples.push_back(elapsed_us(s0, s1));
    }
    print_stats("3b. Color-only tap (headless, 0 layout)", color_samples, "(O(1) recolor)");
  }

  // 2c. Counter with warm Pango (real glyph shaping!)
  {
    HeadlessEngine engine(warm_pango, Size{480.0f, 640.0f});
    auto t0 = Clock::now();
    auto init = engine.load_module(bc_str, "bench_counter.qjsb");
    auto t1 = Clock::now();
    std::printf("%-46s %7.1f us  (mount_items=%zu)\n",
                "2c. Counter first commit (warm Pango, QJSB)",
                elapsed_us(t0, t1),
                init.batch.items.size());

    NodeId btn_id = kInvalidNodeId;
    NodeId theme_btn_id = kInvalidNodeId;
    for (const auto& item : init.batch.items) {
      if (auto* m = std::get_if<MountSetEventMask>(&item)) {
        if (m->mask.has(EventMask::kPress)) {
          if (btn_id == kInvalidNodeId) btn_id = m->id;
          else theme_btn_id = m->id;
        }
      }
    }

    std::vector<double> samples;
    samples.reserve(200);
    for (int i = 0; i < 200; ++i) {
      auto s0 = Clock::now();
      auto turn = engine.dispatch_press(btn_id);
      auto s1 = Clock::now();
      (void)turn;
      samples.push_back(elapsed_us(s0, s1));
    }
    print_stats("3c. Counter tap (real Pango shaping, 200x)", samples, "(GskTextNode runs)");

    std::vector<double> color_samples;
    color_samples.reserve(200);
    for (int i = 0; i < 200; ++i) {
      auto s0 = Clock::now();
      auto turn = engine.dispatch_press(theme_btn_id);
      auto s1 = Clock::now();
      (void)turn;
      color_samples.push_back(elapsed_us(s0, s1));
    }
    print_stats("3d. Color-only tap (Pango recolor, 0 shape)", color_samples, "(0 Yoga, 0 Pango)");
  }
}

void bench_virtualized_list_10k(std::shared_ptr<linux_platform::PangoTextEngine> warm_pango) {
  constexpr const char* kList10kJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, text, prop, append, insert, component } from "cppsh:rt";

const rows = [];
for (let i = 0; i < 10000; i++) {
  rows.push({ id: i, title: "Virtualized Row #" + i, subtitle: "Category " + (i % 8) });
}
const data = signal(rows);

mount(() => component(List, {
  get data() { return data(); },
  itemHeight: 48,
  overscan: 3,
  estimatedViewportHeight: 600,
  style: { flex: 1 },
  renderItem: (item, index) => {
    const row = element("view");
    prop(row, "style", { height: 48, flexDirection: "row", alignItems: "center", paddingHorizontal: 16, gap: 12 });
    const title = element("text");
    prop(title, "style", { fontSize: 15, fontWeight: "bold", color: "#1f2328" });
    insert(title, () => "#" + index() + " " + item().title);
    append(row, title);
    const sub = element("text");
    prop(sub, "style", { fontSize: 13, color: "#656d76" });
    insert(sub, () => item().subtitle);
    append(row, sub);
    return row;
  }
}));
)js";

  auto run_list = [&](const char* label_prefix, std::shared_ptr<TextEngine> te) {
    HeadlessEngine engine(std::move(te), Size{480.0f, 600.0f});
    auto t0 = Clock::now();
    auto init = engine.load_module(kList10kJs, "bench_list.js");
    auto t1 = Clock::now();

    NodeId scroll_id = kInvalidNodeId;
    size_t created_views = 0;
    for (const auto& item : init.batch.items) {
      if (auto* c = std::get_if<MountCreateView>(&item)) {
        ++created_views;
        if (c->kind == ViewKind::Scroll) scroll_id = c->id;
      }
    }
    char name_buf[96];
    std::snprintf(name_buf, sizeof(name_buf), "%s initial mount (10k rows)", label_prefix);
    std::printf("%-46s %7.1f us  (native_views=%zu)\n", name_buf, elapsed_us(t0, t1), created_views);

    // 1-row wheel scroll step (48px)
    std::vector<double> step1;
    step1.reserve(100);
    size_t creates = 0, destroys = 0;
    for (int i = 1; i <= 100; ++i) {
      float y = static_cast<float>(i) * 48.0f;
      auto s0 = Clock::now();
      auto turn = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, y, 480.0f, 600.0f});
      auto s1 = Clock::now();
      step1.push_back(elapsed_us(s0, s1));
      for (const auto& item : turn.batch.items) {
        if (std::holds_alternative<MountCreateView>(item)) ++creates;
        if (std::holds_alternative<MountDestroyView>(item)) ++destroys;
      }
    }
    std::snprintf(name_buf, sizeof(name_buf), "%s scroll 1-row step (48px)", label_prefix);
    char extra[64];
    std::snprintf(extra, sizeof(extra), "(creates=%zu, destroys=%zu)", creates, destroys);
    print_stats(name_buf, step1, extra);

    // Large page-jump scroll step (420px = ~9 rows)
    std::vector<double> step9;
    step9.reserve(100);
    for (int i = 1; i <= 100; ++i) {
      float y = 5000.0f + static_cast<float>(i) * 420.0f;
      auto s0 = Clock::now();
      auto turn = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, y, 480.0f, 600.0f});
      auto s1 = Clock::now();
      (void)turn;
      step9.push_back(elapsed_us(s0, s1));
    }
    std::snprintf(name_buf, sizeof(name_buf), "%s scroll page-jump (420px/9r)", label_prefix);
    print_stats(name_buf, step9, "(ring-buffer recycle)");
  };

  run_list("4a. List 10k [headless]", nullptr);
  run_list("4b. List 10k [warm Pango]", warm_pango);
}

void bench_large_static_tree() {
  // 2,000 cards * 3 native views = 6,001 native views + 4,000 text fragments = 10,001 nodes
  // Comparable in scale to nsh's `link-hints` (2,000 links)
  constexpr const char* kTreeJs = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, bindProp, append, template, clone } from "cppsh:rt";

const cardTmpl = template(["view", { flexDirection: "row", padding: 6, gap: 8, height: 32 },
  ["view", { width: 24, height: 20, borderRadius: 4, backgroundColor: "#0969da" },
    ["text", { fontSize: 11, fontWeight: "bold", color: "#ffffff" }, "AB"]
  ],
  ["text", { fontSize: 13, color: "#1f2328" }, "Link item label"]
]);

const active = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, padding: 8 });

  const badge = element("view");
  prop(badge, "onPress", () => active.update((v) => !v));
  bindProp(badge, "style", () => ({
    height: 28,
    backgroundColor: active() ? "#1f883d" : "#cf222e",
  }));
  append(root, badge);

  for (let i = 0; i < 2000; i++) {
    append(root, clone(cardTmpl));
  }
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{1200.0f, 800.0f});
  auto t0 = Clock::now();
  auto init = engine.load_module(kTreeJs, "bench_2k_tree.js");
  auto t1 = Clock::now();
  std::printf("%-46s %7.1f us  (items=%zu, nodes=%u)\n",
              "5a. 2,000-item tree mount (template/clone)",
              elapsed_us(t0, t1),
              init.batch.items.size(),
              engine.js().allocated_node_count());

  NodeId badge_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) badge_id = m->id;
    }
  }

  std::vector<double> upd;
  upd.reserve(100);
  for (int i = 0; i < 100; ++i) {
    auto s0 = Clock::now();
    auto turn = engine.dispatch_press(badge_id);
    auto s1 = Clock::now();
    (void)turn;
    upd.push_back(elapsed_us(s0, s1));
  }
  print_stats("5b. 1-node update in 10k-node tree (O(1))", upd, "(0 layout, 0 tree walk)");
}

void bench_native_animator() {
  Animator animator;
  constexpr uint32_t kCount = 200;
  for (uint32_t i = 1; i <= kCount; ++i) {
    animator.apply(AnimOpCreate{i, 0.0});
    animator.apply(
        AnimOpBind{i, i + 10, AnimProp::TranslateX, InterpolateRange{0.0, 1.0, 0.0, 200.0, true}});
    animator.apply(AnimOpBind{i, i + 10, AnimProp::Opacity, std::nullopt});
    if (i % 2 == 0) {
      animator.apply(AnimOpStartSpring{i, 1.0, 180.0, 18.0, 1.0});
    } else {
      animator.apply(AnimOpStartTiming{i, 1.0, 1000.0, EasingKind::EaseInOut});
    }
  }

  // Measure 60 ACTIVE frames (all 200 nodes moving every frame!)
  std::vector<double> samples;
  samples.reserve(60);
  for (int frame = 0; frame < 60; ++frame) {
    auto t0 = Clock::now();
    auto updates = animator.step(1.0 / 60.0);
    auto t1 = Clock::now();
    (void)updates;
    samples.push_back(elapsed_us(t0, t1));
  }
  print_stats("6. Native Animator 200 ACTIVE nodes @ 60Hz", samples, "(0 JS calls/frame)");
}

void bench_ade_workload(std::shared_ptr<linux_platform::PangoTextEngine> warm_pango) {
  // Realistic desktop ADE layout (1440x900):
  // - Left sidebar (240px): workspace header + 16 session rows
  // - Center pane (flex: 1): top status bar + 1,200 variable-height rich text / diff / tool rows
  //   in <List estimatedItemHeight={72} stickToBottom={true}> + bottom prompt composer bar
  // - Right inspector (300px): changed files + live streaming metrics
  constexpr const char* kAdeJs = R"js(
import { mount, signal, List } from "cppsh";
import { element, text, prop, bindProp, append, insert, component, template, clone } from "cppsh:rt";

const sessionRowTmpl = template([
  "view",
  { flexDirection: "row", alignItems: "center", height: 32, paddingHorizontal: 10, gap: 8, borderRadius: 6 },
  ["view", { width: 8, height: 8, borderRadius: 4, backgroundColor: "#2da44e" }],
  ["text", { fontSize: 13, color: "#c9d1d9" }, "Agent session"]
]);

const diffFileTmpl = template([
  "view",
  { flexDirection: "row", justifyContent: "space-between", height: 26, paddingHorizontal: 10, alignItems: "center" },
  ["text", { fontSize: 12, fontFamily: "Monospace", color: "#8b949e" }, "libs/core/src/core.cpp"],
  ["text", { fontSize: 12, fontFamily: "Monospace", color: "#3fb950" }, "+42 -8"]
]);

function makeRow(i) {
  const kind = i % 3;
  if (kind === 0) {
    return {
      id: "row-" + i,
      kind: "message",
      header: "Assistant turn #" + i,
      code: "Core::commit()",
      body: "Applied incremental layout update for node batch " + i +
            " keeping Yoga dirtying scoped to changed text leaves and preserving O(1) visual recoloring." +
            ((i % 6 === 0) ? " Verified zero cross-Engine singleton leakage across concurrent sessions." : ""),
      note: "turn " + i + " · 12.4ms",
    };
  }
  if (kind === 1) {
    return {
      id: "row-" + i,
      kind: "diff",
      header: "@@ -142,6 +142,10 @@ libs/platform-linux/src/cppsh_view.cpp (" + i + ")",
      delLine: "- PangoFont* font = MainFontCache::instance().get(pctx, run.font_desc);",
      addLine1: "+ PangoFont* font = d->render_cache ? d->render_cache->get_font(pctx, run.font_desc) : nullptr;",
      addLine2: "+ // Per-Surface render cache eliminates cross-Surface singleton state (#" + i + ")",
      extraLine: (i % 2 === 1) ? "+ if (auto cache = job->render_cache.lock()) cache->put_texture(job->cache_key, tex);" : "",
    };
  }
  return {
    id: "row-" + i,
    kind: "tool",
    header: "Tool: run_command #" + i,
    body: "cmake --build --preset debug-asan && ctest --preset debug-asan --output-on-failure — 78/78 tests passed with zero ASan/UBSan/LSan findings in build #" + i,
  };
}

const initialRows = [];
for (let i = 0; i < 1200; i++) {
  initialRows.push(makeRow(i));
}

const rows = signal(initialRows);
const streamTokens = signal(0);
const streamTailText = signal("Streaming agent response: ");

mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, flexDirection: "row", backgroundColor: "#0d1117" });

  // 1. Left sidebar pane
  const sidebar = element("view");
  prop(sidebar, "style", {
    width: 240,
    padding: 12,
    gap: 6,
    backgroundColor: "#161b22",
    borderRightWidth: 1,
    borderRightColor: "#30363d",
  });
  const sideHeader = element("text");
  prop(sideHeader, "style", { fontSize: 13, fontWeight: "bold", color: "#f0f6fc", marginBottom: 4 });
  append(sideHeader, text("Workspaces (16 active)"));
  append(sidebar, sideHeader);
  for (let s = 0; s < 16; s++) {
    append(sidebar, clone(sessionRowTmpl));
  }
  append(root, sidebar);

  // 2. Center timeline + composer pane
  const center = element("view");
  prop(center, "style", { flex: 1, flexDirection: "column" });

  // Top status bar with button that drives 60 Hz streaming token ticks
  const topbar = element("view");
  prop(topbar, "style", {
    height: 44,
    flexDirection: "row",
    alignItems: "center",
    justifyContent: "space-between",
    paddingHorizontal: 16,
    borderBottomWidth: 1,
    borderBottomColor: "#30363d",
    backgroundColor: "#161b22",
  });
  const topTitle = element("text");
  prop(topTitle, "style", { fontSize: 14, fontWeight: "semiBold", color: "#f0f6fc" });
  insert(topTitle, () => "ADE Session · feat/ade-infrastructure · tokens=" + streamTokens());
  append(topbar, topTitle);

  const streamBtn = element("view");
  prop(streamBtn, "style", { width: 96, height: 28, borderRadius: 6, backgroundColor: "#238636" });
  prop(streamBtn, "onPress", () => {
    const n = streamTokens() + 1;
    streamTokens.set(n);
    streamTailText.update((s) => s + " tok" + n + ((n % 12 === 0) ? "\n" : ""));
    if (n % 20 === 0) {
      const next = rows().slice();
      next.push(makeRow(next.length));
      rows.set(next);
    }
  });
  append(topbar, streamBtn);
  append(center, topbar);

  // Virtualized variable-height <List> (1,200+ rich text/diff rows, stickToBottom)
  const listEl = component(List, {
    get data() { return rows(); },
    keyExtractor: (item) => item.id,
    estimatedItemHeight: 72,
    overscan: 3,
    stickToBottom: true,
    estimatedViewportHeight: 780,
    style: { flex: 1 },
    renderItem: (item, index) => {
      const card = element("view");
      bindProp(card, "style", () => {
        const it = item();
        const isDiff = it.kind === "diff";
        return {
          marginHorizontal: 16,
          marginVertical: 6,
          padding: 10,
          gap: 4,
          borderRadius: 8,
          backgroundColor: isDiff ? "#161b22" : (it.kind === "tool" ? "#131922" : "#0d1117"),
          borderWidth: 1,
          borderColor: "#30363d",
          borderLeftWidth: isDiff ? 3 : 1,
          borderLeftColor: isDiff ? "#3fb950" : "#30363d",
        };
      });

      const title = element("text");
      prop(title, "style", { fontSize: 13, fontWeight: "bold", color: "#58a6ff" });
      insert(title, () => "#" + index() + " " + item().header);
      append(card, title);

      // Rich inline multi-span body (bold / inline monospace code highlight / italic / streaming tail)
      const body = element("text");
      prop(body, "style", { fontSize: 13, lineHeight: 19, color: "#c9d1d9" });

      const spanLead = element("text");
      bindProp(spanLead, "style", () => {
        const it = item();
        if (it.kind === "diff") {
          return { fontFamily: "Monospace", fontSize: 12, color: "#ffa198", backgroundColor: "#3d1b1e" };
        }
        return { fontFamily: "Monospace", fontSize: 12, color: "#79c0ff", backgroundColor: "#1f2937" };
      });
      insert(spanLead, () => {
        const it = item();
        return it.kind === "diff" ? (it.delLine + "\n") : ((it.code || "exec") + " ");
      });
      append(body, spanLead);

      const spanMain = element("text");
      bindProp(spanMain, "style", () => {
        const it = item();
        if (it.kind === "diff") {
          return { fontFamily: "Monospace", fontSize: 12, color: "#7ee787", backgroundColor: "#132e1e" };
        }
        return { fontSize: 13, color: "#c9d1d9" };
      });
      insert(spanMain, () => {
        const it = item();
        const isTail = index() === rows().length - 1;
        if (it.kind === "diff") {
          return it.addLine1 + "\n" + it.addLine2 + (it.extraLine ? ("\n" + it.extraLine) : "");
        }
        return isTail ? (it.body + " " + streamTailText()) : it.body;
      });
      append(body, spanMain);

      const spanNote = element("text");
      prop(spanNote, "style", { fontSize: 11, fontStyle: "italic", color: "#8b949e" });
      insert(spanNote, () => item().note ? ("  [" + item().note + "]") : "");
      append(body, spanNote);

      append(card, body);
      return card;
    },
  });
  append(center, listEl);

  // Bottom prompt composer bar
  const composer = element("view");
  prop(composer, "style", {
    height: 76,
    flexDirection: "row",
    alignItems: "center",
    padding: 12,
    gap: 10,
    borderTopWidth: 1,
    borderTopColor: "#30363d",
    backgroundColor: "#161b22",
  });
  const input = element("input");
  prop(input, "style", { flex: 1, height: 48, padding: 8, borderRadius: 8, borderWidth: 1, borderColor: "#30363d" });
  prop(input, "placeholder", "Ask agent to inspect, edit, or test...");
  append(composer, input);
  append(center, composer);

  append(root, center);

  // 3. Right inspector pane
  const inspector = element("view");
  prop(inspector, "style", {
    width: 300,
    padding: 12,
    gap: 6,
    backgroundColor: "#161b22",
    borderLeftWidth: 1,
    borderLeftColor: "#30363d",
  });
  const inspTitle = element("text");
  prop(inspTitle, "style", { fontSize: 13, fontWeight: "bold", color: "#f0f6fc" });
  append(inspTitle, text("Changed Files (12)"));
  append(inspector, inspTitle);
  for (let f = 0; f < 12; f++) {
    append(inspector, clone(diffFileTmpl));
  }
  append(root, inspector);

  return root;
});
)js";

  auto run_ade = [&](const char* prefix, std::shared_ptr<TextEngine> te) {
    HeadlessEngine engine(std::move(te), Size{1440.0f, 900.0f});
    auto t0 = Clock::now();
    auto init = engine.load_module(kAdeJs, "bench_ade.js");
    auto t1 = Clock::now();
    if (!init.js.ok) {
      std::fprintf(stderr, "[bench] ADE JS error: %s\n", init.js.error.c_str());
      return;
    }

    NodeId scroll_id = kInvalidNodeId;
    NodeId stream_btn_id = kInvalidNodeId;
    size_t created_views = 0;
    float current_scroll_y = 0.0f;
    for (const auto& item : init.batch.items) {
      if (auto* c = std::get_if<MountCreateView>(&item)) {
        ++created_views;
        if (c->kind == ViewKind::Scroll && scroll_id == kInvalidNodeId) scroll_id = c->id;
      } else if (auto* em = std::get_if<MountSetEventMask>(&item)) {
        if (em->mask.has(EventMask::kPress) && stream_btn_id == kInvalidNodeId) {
          stream_btn_id = em->id;
        }
      } else if (auto* so = std::get_if<MountSetScrollOffset>(&item)) {
        if (so->id == scroll_id) current_scroll_y = so->offset.y;
      }
    }

    char name_buf[96];
    std::snprintf(name_buf, sizeof(name_buf), "%s mount (3-pane, 1.2k var rows)", prefix);
    std::printf("%-46s %7.1f us  (native_views=%zu)\n", name_buf, elapsed_us(t0, t1), created_views);

    // 120 frames of 60 Hz streaming tail token updates (stickToBottom active!)
    std::vector<double> stream_samples;
    stream_samples.reserve(120);
    size_t stick_adjusts = 0;
    for (int i = 0; i < 120; ++i) {
      auto s0 = Clock::now();
      auto turn = engine.dispatch_press(stream_btn_id);
      auto s1 = Clock::now();
      stream_samples.push_back(elapsed_us(s0, s1));
      for (const auto& item : turn.batch.items) {
        if (auto* so = std::get_if<MountSetScrollOffset>(&item)) {
          if (so->id == scroll_id) {
            current_scroll_y = so->offset.y;
            ++stick_adjusts;
          }
        }
      }
    }
    char extra[64];
    std::snprintf(extra, sizeof(extra), "(stick_scrolls=%zu, 120f)", stick_adjusts);
    std::snprintf(name_buf, sizeof(name_buf), "%s 60Hz stream tail + stickBottom", prefix);
    print_stats(name_buf, stream_samples, extra);

    // Variable-height 1-row step scroll upward through rich text/diff rows (unpins stickToBottom)
    std::vector<double> step_samples;
    step_samples.reserve(80);
    float start_y = std::max(6000.0f, current_scroll_y);
    for (int i = 1; i <= 80; ++i) {
      float y = std::max(0.0f, start_y - static_cast<float>(i) * 72.0f);
      auto s0 = Clock::now();
      auto turn = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, y, 900.0f, 780.0f});
      auto s1 = Clock::now();
      (void)turn;
      step_samples.push_back(elapsed_us(s0, s1));
    }
    std::snprintf(name_buf, sizeof(name_buf), "%s var-height scroll 1-step (72px)", prefix);
    print_stats(name_buf, step_samples, "(Fenwick + rich spans)");

    // Variable-height page-jump scroll across timeline (480px steps)
    std::vector<double> jump_samples;
    jump_samples.reserve(80);
    for (int i = 1; i <= 80; ++i) {
      float y = static_cast<float>((i * 480) % 60000);
      auto s0 = Clock::now();
      auto turn = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, y, 900.0f, 780.0f});
      auto s1 = Clock::now();
      (void)turn;
      jump_samples.push_back(elapsed_us(s0, s1));
    }
    std::snprintf(name_buf, sizeof(name_buf), "%s var-height page-jump (480px)", prefix);
    print_stats(name_buf, jump_samples, "(ring-buffer recycle)");
  };

  run_ade("7a. ADE [headless]", nullptr);
  run_ade("7b. ADE [warm Pango]", warm_pango);
}

}  // namespace

int main() {
  std::printf("=== cppsh Performance Benchmarks (Linux x86_64, Release + ThinLTO) ===\n");

  // Warm Pango/Fontconfig once (separate from per-commit benchmarks)
  auto w0 = Clock::now();
  auto warm_pango = std::make_shared<linux_platform::PangoTextEngine>();
  {
    AttributedText probe;
    probe.spans.push_back(TextSpan{"Warmup 123", TextStyle{}});
    (void)warm_pango->measure(probe, 0.0f);
  }
  auto w1 = Clock::now();
  std::printf("%-46s %7.1f us  (one-time Fontconfig init)\n",
              "0. Cold Pango/Fontconfig warmup",
              elapsed_us(w0, w1));

  bench_reactive_diamond();
  bench_counter(warm_pango);
  bench_virtualized_list_10k(warm_pango);
  bench_large_static_tree();
  bench_native_animator();
  bench_ade_workload(warm_pango);
  return 0;
}
