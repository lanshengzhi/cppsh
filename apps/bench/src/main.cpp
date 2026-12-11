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
  return 0;
}
