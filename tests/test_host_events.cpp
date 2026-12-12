#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace cppsh;

namespace {

std::shared_ptr<NativeRegistry> make_event_registry() {
  auto reg = std::make_shared<NativeRegistry>();
  reg->module("host/test")
      .fn("ping", [](std::span<const NativeValue>) { return NativeValue("pong"); });
  reg->module("host/other")
      .fn("noop", [](std::span<const NativeValue>) { return NativeValue(nullptr); });
  return reg;
}

NodeId find_first_text(const MountBatch& batch) {
  for (const auto& item : batch.items) {
    if (const auto* cv = std::get_if<MountCreateView>(&item); cv && cv->kind == ViewKind::Text) {
      return cv->id;
    }
  }
  return kInvalidNodeId;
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

TEST_CASE("Host events: on() delivers payloads, isolates modules/events, and unsubscribes idempotently") {
  HeadlessEngine::Options opts;
  opts.registry = make_event_registry();

  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, append, insert } from "cppsh:rt";
import { on, ping } from "host/test";
import { on as onOther } from "host/other";

const log = signal("init");
let callsA = 0;
let callsB = 0;
const unsubA = on("tick", (p) => {
  callsA += 1;
  log.set(`A:${p.msg}:${p.n}:${p.flag}:${(p.items || []).join(",")}:${ping()}`);
});
const unsubB = on("tick", (p) => {
  callsB += 1;
  log.set(`B:${p.msg}`);
});
on("single", (p) => {
  log.set(`A:${p.msg}:${p.n}:${p.flag}:${p.items.join(",")}:${ping()}`);
});
on("other-event", () => log.set("wrong-event"));
onOther("tick", () => log.set("wrong-module"));

mount(() => {
  const root = element("view");
  const t = element("text");
  insert(t, () => `${log()}|${callsA},${callsB}`);
  append(root, t);

  const btnUnsubA = element("view");
  prop(btnUnsubA, "onPress", () => { unsubA(); unsubA(); });
  append(root, btnUnsubA);

  return root;
});
)js";

  HeadlessEngine engine(std::move(opts));
  auto init = engine.load_module(kBundle, "events.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(engine.js().active_host_subscription_count() == 5);

  NodeId text_id = find_first_text(init.batch);
  auto buttons = find_press_buttons(init.batch);
  REQUIRE(text_id != kInvalidNodeId);
  REQUIRE(buttons.size() == 1);

  NativeValue::Object payload;
  payload["msg"] = "hello";
  payload["n"] = 42.0;
  payload["flag"] = true;
  payload["items"] = NativeValue::Array{NativeValue("x"), NativeValue("y")};

  auto r0 = engine.emit_host_event("host/test", "single", NativeValue(payload));
  REQUIRE_MESSAGE(r0.js.ok, r0.js.error);
  CHECK(engine.core().node_plain_text(text_id) == "A:hello:42:true:x,y:pong|0,0");

  auto r1 = engine.emit_host_event("host/test", "tick", NativeValue(payload));
  REQUIRE_MESSAGE(r1.js.ok, r1.js.error);
  auto txt1 = engine.core().node_plain_text(text_id).value_or("");
  CHECK(txt1.ends_with("|1,1"));

  auto r2 = engine.emit_host_event("host/test", "tick", NativeValue::Object{{"msg", "second"}});
  REQUIRE_MESSAGE(r2.js.ok, r2.js.error);
  auto txt2 = engine.core().node_plain_text(text_id).value_or("");
  CHECK(txt2.ends_with("|2,2"));

  // Unsubscribe A (twice -> idempotent); only B remains on "tick".
  auto t_unsub = engine.dispatch_press(buttons[0]);
  REQUIRE_MESSAGE(t_unsub.js.ok, t_unsub.js.error);
  CHECK(engine.js().active_host_subscription_count() == 4);

  auto r3 = engine.emit_host_event("host/test", "tick", NativeValue::Object{{"msg", "third"}});
  REQUIRE_MESSAGE(r3.js.ok, r3.js.error);
  CHECK(engine.core().node_plain_text(text_id) == "B:third|2,3");

  // Event names and module names are isolated.
  REQUIRE(engine.emit_host_event("host/test", "other-event", NativeValue(nullptr)).js.ok);
  CHECK(engine.core().node_plain_text(text_id) == "wrong-event|2,3");
  REQUIRE(engine.emit_host_event("host/other", "tick", NativeValue(nullptr)).js.ok);
  CHECK(engine.core().node_plain_text(text_id) == "wrong-module|2,3");
}

TEST_CASE("Host events: mid-dispatch self-unsubscribe and reactive owner cleanup on branch disposal") {
  HeadlessEngine::Options opts;
  opts.registry = make_event_registry();

  constexpr const char* kBundle = R"js(
import { mount, signal, cleanup } from "cppsh";
import { element, prop, append, insert, component, cond } from "cppsh:rt";
import { on } from "host/test";

const show = signal(true);
const log = signal("none");
let scopedCalls = 0;
let selfCalls = 0;

const unsubSelf = on("self", () => {
  selfCalls += 1;
  log.set("self:" + selfCalls);
  unsubSelf();
});

globalThis.__getScopedCalls = () => scopedCalls;

function ScopedListener() {
  on("scoped", (p) => {
    scopedCalls += 1;
    log.set("scoped:" + p + ":" + scopedCalls);
  });
  const t = element("text");
  insert(t, () => "scoped-mounted");
  return t;
}

mount(() => {
  const root = element("view");
  const t = element("text");
  insert(t, () => log());
  append(root, t);

  insert(root, cond(() => show(), () => component(ScopedListener, {}), () => null));

  const btnToggle = element("view");
  prop(btnToggle, "onPress", () => show.update((v) => !v));
  append(root, btnToggle);

  return root;
});
)js";

  HeadlessEngine engine(std::move(opts));
  auto init = engine.load_module(kBundle, "cleanup.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);
  CHECK(engine.js().active_host_subscription_count() == 2);

  NodeId text_id = find_first_text(init.batch);
  auto buttons = find_press_buttons(init.batch);
  REQUIRE(text_id != kInvalidNodeId);
  REQUIRE(buttons.size() == 1);

  REQUIRE(engine.emit_host_event("host/test", "scoped", NativeValue("a")).js.ok);
  CHECK(engine.core().node_plain_text(text_id) == "scoped:a:1");

  // Unmount branch -> graph.on_cleanup releases the scoped listener handle.
  auto t_off = engine.dispatch_press(buttons[0]);
  REQUIRE_MESSAGE(t_off.js.ok, t_off.js.error);
  CHECK(engine.js().active_host_subscription_count() == 1);

  REQUIRE(engine.emit_host_event("host/test", "scoped", NativeValue("b")).js.ok);
  CHECK(engine.core().node_plain_text(text_id) == "scoped:a:1");

  // Re-mount branch -> subscribes again cleanly.
  auto t_on = engine.dispatch_press(buttons[0]);
  REQUIRE_MESSAGE(t_on.js.ok, t_on.js.error);
  CHECK(engine.js().active_host_subscription_count() == 2);

  REQUIRE(engine.emit_host_event("host/test", "scoped", NativeValue("c")).js.ok);
  CHECK(engine.core().node_plain_text(text_id) == "scoped:c:2");

  // Self-unsubscribe during dispatch.
  REQUIRE(engine.emit_host_event("host/test", "self", NativeValue(nullptr)).js.ok);
  CHECK(engine.core().node_plain_text(text_id) == "self:1");
  CHECK(engine.js().active_host_subscription_count() == 1);
  REQUIRE(engine.emit_host_event("host/test", "self", NativeValue(nullptr)).js.ok);
  CHECK(engine.core().node_plain_text(text_id) == "self:1");
}

TEST_CASE("Host events: dual-thread Engine receives background-thread emit_host_event safely") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";
import { on } from "host/test";

const total = signal(0);
on("increment", (p) => total.update((v) => v + (p && p.amount ? p.amount : 1)));

mount(() => {
  const t = element("text");
  insert(t, () => "total=" + total());
  return t;
});
)js";

  std::mutex mu;
  std::condition_variable cv;
  int last_total = -1;
  bool initial_mounted = false;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.registry = make_event_registry();
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
  cfg.on_mount = [&](MountBatch batch) {
    std::lock_guard lock(mu);
    for (const auto& item : batch.items) {
      if (const auto* tl = std::get_if<MountSetTextLayout>(&item); tl && tl->layout) {
        const std::string txt = tl->layout->content.plain_text();
        if (txt == "total=0") initial_mounted = true;
        if (txt.starts_with("total=")) {
          last_total = std::atoi(txt.c_str() + 6);
        }
      }
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    std::lock_guard lock(mu);
    errors.push_back(std::move(err));
    cv.notify_all();
  };

  Engine engine(std::move(cfg));
  engine.load_module(kBundle, "dual_events.js");
  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return initial_mounted; }));
  }

  constexpr int kThreads = 4;
  constexpr int kPerThread = 25;
  std::vector<std::thread> workers;
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&engine]() {
      for (int i = 0; i < kPerThread; ++i) {
        engine.emit_host_event("host/test", "increment", NativeValue::Object{{"amount", 1.0}});
      }
    });
  }
  for (auto& w : workers) w.join();

  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() {
      return last_total == kThreads * kPerThread;
    }));
    CHECK(errors.empty());
  }
  engine.stop();
}

TEST_CASE("Host events: listener exceptions are reported without leaks and hot reload releases listeners") {
  HeadlessEngine::Options opts;
  opts.registry = make_event_registry();
  HeadlessEngine engine(std::move(opts));

  constexpr const char* kThrower = R"js(
import { mount } from "cppsh";
import { element } from "cppsh:rt";
import { on } from "host/test";
on("boom", () => { throw new Error("listener-failed"); });
mount(() => element("view"));
)js";
  auto r1 = engine.load_module(kThrower, "thrower.js");
  REQUIRE_MESSAGE(r1.js.ok, r1.js.error);
  CHECK(engine.js().active_host_subscription_count() == 1);

  auto r_err = engine.emit_host_event("host/test", "boom", NativeValue(1));
  CHECK_FALSE(r_err.js.ok);
  CHECK(r_err.js.error.find("listener-failed") != std::string::npos);

  // Hot reload destroys the previous JsRuntime (freeing all retained listener handles).
  constexpr const char* kClean = R"js(
import { mount } from "cppsh";
import { element } from "cppsh:rt";
mount(() => element("view"));
)js";
  auto r2 = engine.reload_module(kClean, "clean.js");
  REQUIRE_MESSAGE(r2.js.ok, r2.js.error);
  CHECK(engine.js().active_host_subscription_count() == 0);
}
