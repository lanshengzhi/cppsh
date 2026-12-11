#include "cppsh/core/reactive.hpp"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using namespace cppsh;

TEST_CASE("ReactiveGraph: signal and effect basic tracking") {
  ReactiveGraph g;
  int value = 0;
  int effect_runs = 0;
  int observed = -1;

  SignalId sig{};
  OwnerId root = g.create_root([&](OwnerId) {
    sig = g.create_signal();
    g.create_effect([&]() {
      g.track_signal(sig);
      ++effect_runs;
      observed = value;
    });
  });

  CHECK(effect_runs == 1);
  CHECK(observed == 0);

  value = 42;
  g.notify_signal(sig);
  CHECK(effect_runs == 2);
  CHECK(observed == 42);

  g.dispose_owner(root);
  value = 99;
  g.notify_signal(sig);
  CHECK(effect_runs == 2);
}

TEST_CASE("ReactiveGraph: diamond dependency is glitch-free") {
  ReactiveGraph g;
  int a = 1;
  int b = 0;
  int c = 0;
  int d_runs = 0;
  int d_sum = 0;

  SignalId sig_a{};
  ComputationId memo_b{};
  ComputationId memo_c{};

  g.create_root([&](OwnerId) {
    sig_a = g.create_signal();

    memo_b = g.create_memo([&]() {
      g.track_signal(sig_a);
      int next = a * 2;
      bool changed = (next != b);
      b = next;
      return changed;
    });

    memo_c = g.create_memo([&]() {
      g.track_signal(sig_a);
      int next = a * 3;
      bool changed = (next != c);
      c = next;
      return changed;
    });

    g.create_effect([&]() {
      g.track_memo(memo_b);
      g.track_memo(memo_c);
      ++d_runs;
      d_sum = b + c;
    });
  });

  CHECK(d_runs == 1);
  CHECK(d_sum == 5);

  a = 10;
  g.notify_signal(sig_a);
  // Effect must run strictly once, never observing stale (b=20, c=3)
  CHECK(d_runs == 2);
  CHECK(d_sum == 50);
}

TEST_CASE("ReactiveGraph: batch coalesces multiple signal writes") {
  ReactiveGraph g;
  int x = 1;
  int y = 2;
  int runs = 0;
  int sum = 0;

  SignalId sx{}, sy{};
  g.create_root([&](OwnerId) {
    sx = g.create_signal();
    sy = g.create_signal();
    g.create_effect([&]() {
      g.track_signal(sx);
      g.track_signal(sy);
      ++runs;
      sum = x + y;
    });
  });

  CHECK(runs == 1);
  CHECK(sum == 3);

  g.batch([&]() {
    x = 10;
    g.notify_signal(sx);
    y = 20;
    g.notify_signal(sy);
  });

  CHECK(runs == 2);
  CHECK(sum == 30);
}

TEST_CASE("ReactiveGraph: owner cleanups run on re-execution and disposal") {
  ReactiveGraph g;
  int v = 0;
  std::vector<std::string> log;
  SignalId sig{};

  OwnerId root = g.create_root([&](OwnerId) {
    sig = g.create_signal();
    g.on_cleanup([&]() { log.push_back("root-cleanup"); });
    g.create_effect([&]() {
      g.track_signal(sig);
      int cur = v;
      log.push_back("run-" + std::to_string(cur));
      g.on_cleanup([&, cur]() { log.push_back("cleanup-" + std::to_string(cur)); });
    });
  });

  REQUIRE(log == std::vector<std::string>{"run-0"});

  v = 1;
  g.notify_signal(sig);
  REQUIRE(log == std::vector<std::string>{"run-0", "cleanup-0", "run-1"});

  g.dispose_owner(root);
  REQUIRE(log == std::vector<std::string>{"run-0", "cleanup-0", "run-1", "cleanup-1", "root-cleanup"});
}

TEST_CASE("ReactiveGraph: dynamic dependency switching unlinks unused signals") {
  ReactiveGraph g;
  bool use_a = true;
  int a = 1, b = 100;
  int runs = 0, observed = 0;
  SignalId s_flag{}, s_a{}, s_b{};

  g.create_root([&](OwnerId) {
    s_flag = g.create_signal();
    s_a = g.create_signal();
    s_b = g.create_signal();
    g.create_effect([&]() {
      g.track_signal(s_flag);
      ++runs;
      if (use_a) {
        g.track_signal(s_a);
        observed = a;
      } else {
        g.track_signal(s_b);
        observed = b;
      }
    });
  });

  CHECK(runs == 1);
  CHECK(observed == 1);

  // b is not tracked -> must not trigger effect
  b = 200;
  g.notify_signal(s_b);
  CHECK(runs == 1);

  // Switch branch to b
  use_a = false;
  g.notify_signal(s_flag);
  CHECK(runs == 2);
  CHECK(observed == 200);

  // a was unlinked -> must not trigger effect!
  a = 999;
  g.notify_signal(s_a);
  CHECK(runs == 2);

  // b now triggers effect
  b = 300;
  g.notify_signal(s_b);
  CHECK(runs == 3);
  CHECK(observed == 300);
}

TEST_CASE("ReactiveGraph: context inheritance and error boundary dispatch") {
  ReactiveGraph g;
  std::optional<uint32_t> outer_val;
  std::optional<uint32_t> inner_val;
  std::string caught;

  g.create_root([&](OwnerId root) {
    g.set_context(1, 42);
    g.set_error_handler([&](const std::string& e) { caught = e; });
    outer_val = g.get_context(1);

    OwnerId child = g.create_child_owner(root);
    g.run_with_owner(child, [&]() {
      CHECK(g.get_context(1) == 42u);
      g.set_context(1, 99);
      inner_val = g.get_context(1);
      CHECK(g.dispatch_error("boom"));
    });
  });

  CHECK(outer_val == 42u);
  CHECK(inner_val == 99u);
  CHECK(caught == "boom");
}
