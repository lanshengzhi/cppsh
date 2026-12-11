#include "cppsh/core/animation.hpp"
#include "cppsh/core/reactive.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <numeric>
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
  std::printf("%-42s avg=%7.1f us  p50=%7.1f us  p95=%7.1f us  %s\n", name, avg, p50, p95, extra);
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
  std::printf("%-42s avg=%7.3f us/update  (10k iters, sink=%d)\n",
              "1. ReactiveGraph diamond update",
              us_per_op,
              sink);
}

void bench_counter_incremental() {
  constexpr const char* kCounterJs = R"js(
import { mount, signal } from "cppsh";
import { element, text, prop, bindProp, append, insert } from "cppsh:rt";

const count = signal(0);
mount(() => {
  const root = element("view");
  prop(root, "style", { flex: 1, padding: 24, gap: 16 });
  const t = element("text");
  bindProp(t, "style", () => ({ fontSize: 48, color: count() % 2 === 0 ? "#1f2328" : "#cf222e" }));
  insert(t, () => "Count: " + count());
  append(root, t);
  const btn = element("view");
  prop(btn, "onPress", () => count.update((c) => c + 1));
  prop(btn, "style", { height: 44, backgroundColor: "#1f883d" });
  append(btn, text("+1"));
  append(root, btn);
  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{480.0f, 640.0f});

  auto t0 = Clock::now();
  auto init = engine.load_module(kCounterJs, "bench_counter.js");
  auto t1 = Clock::now();
  std::printf("%-42s %7.1f us  (mount_items=%zu)\n",
              "2. Counter initial mount (Pango+Yoga)",
              elapsed_us(t0, t1),
              init.batch.items.size());

  NodeId btn_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) btn_id = m->id;
    }
  }

  std::vector<double> samples;
  samples.reserve(200);
  size_t last_items = 0;
  for (int i = 0; i < 200; ++i) {
    auto s0 = Clock::now();
    auto turn = engine.dispatch_press(btn_id);
    auto s1 = Clock::now();
    samples.push_back(elapsed_us(s0, s1));
    last_items = turn.batch.items.size();
  }
  char extra[64];
  std::snprintf(extra, sizeof(extra), "(mount_items/click=%zu)", last_items);
  print_stats("3. Counter incremental click (200x)", samples, extra);
}

void bench_virtualized_list_10k() {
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

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{480.0f, 600.0f});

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
  std::printf("%-42s %7.1f us  (native_views=%zu for 10,000 rows)\n",
              "4. Virtualized <List> 10k initial mount",
              elapsed_us(t0, t1),
              created_views);

  std::vector<double> samples;
  samples.reserve(100);
  size_t scroll_creates = 0;
  size_t scroll_destroys = 0;
  for (int i = 1; i <= 100; ++i) {
    float y = static_cast<float>(i) * 420.0f;
    auto s0 = Clock::now();
    auto turn = engine.dispatch_scroll(scroll_id, ScrollMetrics{0.0f, y, 480.0f, 600.0f});
    auto s1 = Clock::now();
    samples.push_back(elapsed_us(s0, s1));
    for (const auto& item : turn.batch.items) {
      if (std::holds_alternative<MountCreateView>(item)) ++scroll_creates;
      if (std::holds_alternative<MountDestroyView>(item)) ++scroll_destroys;
    }
  }
  char extra[96];
  std::snprintf(extra,
                sizeof(extra),
                "(creates=%zu, destroys=%zu across 100 jumps)",
                scroll_creates,
                scroll_destroys);
  print_stats("5. Virtualized <List> 10k scroll step", samples, extra);
}

void bench_native_animator() {
  Animator animator;
  constexpr uint32_t kCount = 200;
  for (uint32_t i = 1; i <= kCount; ++i) {
    animator.apply(AnimOpCreate{i, 0.0});
    animator.apply(AnimOpBind{i, i + 10, AnimProp::TranslateX, InterpolateRange{0.0, 1.0, 0.0, 200.0, true}});
    animator.apply(AnimOpBind{i, i + 10, AnimProp::Opacity, std::nullopt});
    if (i % 2 == 0) {
      animator.apply(AnimOpStartSpring{i, 1.0, 180.0, 18.0, 1.0});
    } else {
      animator.apply(AnimOpStartTiming{i, 1.0, 500.0, EasingKind::EaseInOut});
    }
  }

  std::vector<double> samples;
  samples.reserve(120);
  for (int frame = 0; frame < 120; ++frame) {
    auto t0 = Clock::now();
    auto updates = animator.step(1.0 / 60.0);
    auto t1 = Clock::now();
    (void)updates;
    samples.push_back(elapsed_us(t0, t1));
  }
  print_stats("6. Native Animator 200 nodes @ 60Hz tick", samples, "(0 JS calls/frame)");
}

}  // namespace

int main() {
  std::printf("=== cppsh M4 Performance Benchmarks (Linux x86_64) ===\n");
  bench_reactive_diamond();
  bench_counter_incremental();
  bench_virtualized_list_10k();
  bench_native_animator();
  return 0;
}
