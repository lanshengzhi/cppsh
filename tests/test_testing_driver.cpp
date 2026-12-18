#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

using namespace cppsh;

TEST_CASE("TestDriver: cppsh/testing queries, events, mocks and timers run end-to-end") {
  constexpr const char* kSuite = R"js(
import { test, describe, beforeEach, expect, render, screen, press, typeText, advanceTime, setHttpHandler, mock } from "cppsh/testing";
import { signal, Text, View, Input } from "cppsh";
import { element, prop, insert, bindProp, append } from "cppsh:rt";

mock.module("host/demo", () => ({
  greet: (name) => "Hello " + name,
}));

const { greet } = await import("host/demo");

function Demo() {
  const count = signal(0);
  const text = signal("");

  const root = element("view");
  prop(root, "testID", "root");
  prop(root, "style", { width: 300, height: 300, padding: 12, gap: 8 });

  const counter = element("text");
  prop(counter, "testID", "counter");
  prop(counter, "onPress", () => count.set(count() + 1));
  insert(counter, () => "Count: " + count());

  const childBtn = element("view");
  prop(childBtn, "testID", "child-btn");
  prop(childBtn, "onPress", () => count.set(count() + 10));
  const childTxt = element("text");
  insert(childTxt, "Press child text");

  const field = element("input");
  prop(field, "testID", "field");
  prop(field, "placeholder", "Type here");
  bindProp(field, "value", () => text());
  prop(field, "onChangeText", (v) => text.set(v));

  const mirror = element("text");
  prop(mirror, "testID", "mirror");
  insert(mirror, () => text());

  const timerBtn = element("text");
  prop(timerBtn, "testID", "timer");
  prop(timerBtn, "onPress", () => setTimeout(() => count.set(99), 250));
  insert(timerBtn, "Start timer");

  const fetchBtn = element("text");
  prop(fetchBtn, "testID", "fetch-btn");
  prop(fetchBtn, "onPress", async () => {
    const res = await fetch("https://example.test/ping");
    count.set(res.status);
  });
  insert(fetchBtn, "Fetch");

  const greetNode = element("text");
  prop(greetNode, "testID", "greet");
  insert(greetNode, greet("cppsh"));

  append(root, counter);
  append(root, childBtn);
  append(childBtn, childTxt);
  append(root, field);
  append(root, mirror);
  append(root, timerBtn);
  append(root, fetchBtn);
  append(root, greetNode);
  return root;
}

describe("demo suite", () => {
  beforeEach(() => {
    render(() => Demo());
  });

  test("testID, text query and press bubbling work", () => {
    expect(screen.getByTestId("greet").text).toBe("Hello cppsh");
    expect(screen.getByTestId("counter").text).toBe("Count: 0");
    press(screen.getByText("Press child text"));
    expect(screen.getByTestId("counter").text).toBe("Count: 10");
  });

  test("controlled Input receives typeText", () => {
    const input = screen.getByPlaceholder("Type here");
    typeText(input, "cppsh-ade");
    expect(screen.getByTestId("mirror").text).toBe("cppsh-ade");
  });

  test("virtual clock fires timers and fetch uses JS mock", async () => {
    press(screen.getByTestId("timer"));
    expect(screen.getByTestId("counter").text).toBe("Count: 0");
    advanceTime(250);
    expect(screen.getByTestId("counter").text).toBe("Count: 99");

    setHttpHandler((req) => ({ status: req.url.endsWith("/ping") ? 204 : 404, body: "" }));
    press(screen.getByTestId("fetch-btn"));
    await Promise.resolve();
    expect(screen.getByTestId("counter").text).toBe("Count: 204");
  });
});
)js";

  HeadlessEngine engine(std::make_shared<FallbackTextEngine>(), Size{480.0f, 680.0f});
  auto res = engine.load_module(kSuite, "suite.test.js");
  INFO(res.js.error);
  REQUIRE(res.js.ok);
  auto summary = engine.run_tests();
  INFO(summary.json);
  CHECK(summary.passed == 3);
  CHECK(summary.failed == 0);
  CHECK(engine.core().node_count() <= 1);
}

TEST_CASE(
    "TestDriver: viewport options, WebSocket injection, clone testID cleanup and mock errors") {
  HeadlessEngine engine(std::make_shared<FallbackTextEngine>(), Size{480.0f, 680.0f});
  constexpr const char* kSuite = R"js(
import { test, expect, render, screen, cleanup, emitWsEvent, mock } from "cppsh/testing";
import { element, prop, insert, append, template, clone } from "cppsh:rt";
import { signal } from "cppsh";

test("__CPPSH_TEST__ is set before module evaluation", () => {
  expect(globalThis.__CPPSH_TEST__).toBe(true);
});

test("render honors viewport width and height", () => {
  render(() => {
    const v = element("view");
    prop(v, "testID", "vp-root");
    prop(v, "style", { flex: 1 });
    return v;
  }, { width: 320, height: 200 });
  const root = screen.getByTestId("vp-root");
  expect(root.frame.width).toBe(320);
  expect(root.frame.height).toBe(200);
});

test("emitWsEvent delivers messages to WebSocket under test", async () => {
  const ws = new WebSocket("wss://example.test/socket");
  const msg = signal("idle");
  render(() => {
    const t = element("text");
    prop(t, "testID", "ws-status");
    insert(t, () => msg());
    ws.onmessage = (ev) => msg.set(ev.data);
    return t;
  });
  const wsId = 1;
  emitWsEvent(wsId, { type: "open" });
  emitWsEvent(wsId, { type: "message", data: "pong" });
  await Promise.resolve();
  expect(screen.getByTestId("ws-status").text).toBe("pong");
  ws.close();
});

test("cloned template descendants clear testID on cleanup", () => {
  const tpl = template(["view", null, ["text", null, "cloned"]]);
  render(() => {
    const v = element("view");
    const c = clone(tpl);
    prop(c, "testID", "cloned-box");
    append(v, c);
    return v;
  });
  expect(screen.getByTestId("cloned-box")).toBeTruthy();
  cleanup();
  expect(screen.queryByTestId("cloned-box")).toBeNull();
  render(() => {
    const v = element("view");
    const c = clone(tpl);
    prop(c, "testID", "cloned-box");
    append(v, c);
    return v;
  });
  expect(screen.getByTestId("cloned-box").children[0].text).toBe("cloned");
});

test("mock.module factory exceptions propagate to JS caller", () => {
  let caught = false;
  try {
    mock.module("host/bad", () => { throw new Error("boom"); });
  } catch (e) {
    caught = true;
  }
  expect(caught).toBe(true);
});
)js";
  auto res = engine.load_module(kSuite, "edge.test.js");
  INFO(res.js.error);
  REQUIRE(res.js.ok);
  auto summary = engine.run_tests();
  INFO(summary.json);
  CHECK(summary.passed == 5);
  CHECK(summary.failed == 0);
}

TEST_CASE("TestDriver: afterEach, container tree, viewport reset, fetch rejection and bg async") {
  NativeRegistry registry;
  registry.module("host/bg").async_fn(
      "ping", [](std::span<const NativeValue>, NativeAsyncCallback done) {
        std::thread([done = std::move(done)]() mutable {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
          done(NativeAsyncResult::resolve(NativeValue("pong")));
        }).detach();
      });

  HeadlessEngine engine(
      HeadlessEngine::Options{std::make_shared<FallbackTextEngine>(),
                              std::make_shared<const NativeRegistry>(std::move(registry)),
                              Size{480.0f, 680.0f},
                              {},
                              {},
                              {}});
  constexpr const char* kSuite = R"js(
import { test, describe, afterEach, expect, render, screen, advanceTime, setHttpHandler } from "cppsh/testing";
import { ping } from "host/bg";
import { signal, Text, View } from "cppsh";
import { element, prop, insert, append } from "cppsh:rt";

const fired = [];

describe("hooks", () => {
  afterEach(() => { fired.push("after"); });
  test("passing afterEach does not fail the test", () => {
    expect(1).toBe(1);
  });
});

describe("bad hooks", () => {
  afterEach(() => { throw new Error("after-boom"); });
  test("throwing afterEach fails a passing test", () => {});
  test("original test error is preserved", () => { throw new Error("original-boom"); });
});

test("container returns the rendered TestNode tree", () => {
  const { container } = render(() => {
    const t = element("text");
    prop(t, "testID", "hello");
    insert(t, "world");
    return t;
  });
  expect(container.children.length).toBe(1);
  expect(container.children[0].tag).toBe("text");
  expect(container.children[0].text).toBe("world");
  expect(container.children[0].frame.width).toBeGreaterThan(0);
});

test("custom viewport is used within its own test", () => {
  render(() => {
    const v = element("view");
    prop(v, "style", { flex: 1 });
    return v;
  }, { width: 300, height: 220 });
  expect(screen.tree().children[0].frame.width).toBe(300);
});

test("viewport resets to initial size and screen queries flush signal writes", () => {
  const count = signal(1);
  render(() => {
    const v = element("view");
    prop(v, "testID", "root");
    prop(v, "style", { flex: 1 });
    const t = element("text");
    prop(t, "testID", "count");
    insert(t, () => String(count()));
    append(v, t);
    return v;
  });
  expect(screen.getByTestId("root").frame.width).toBe(480);
  expect(screen.getByTestId("root").frame.height).toBe(680);
  count.set(7);
  expect(screen.getByTestId("count").text).toBe("7");
});

test("mock fetch handler exception rejects fetch instead of hanging", async () => {
  setHttpHandler(() => { throw new Error("http-boom"); });
  let msg = "";
  try {
    await fetch("https://example.test/fail");
  } catch (e) {
    msg = e.message;
  }
  expect(msg).toContain("http-boom");
});

test("background async await does not advance virtual clock and negative advanceTime is safe", async () => {
  setTimeout(() => fired.push("timer-fired"), 30);
  const res = await ping();
  expect(res).toBe("pong");
  advanceTime(-100);
  expect(fired.includes("timer-fired")).toBe(false);
});

test("afterEach actually ran", () => {
  expect(fired.includes("after")).toBe(true);
  expect(fired.includes("timer-fired")).toBe(false);
});
)js";
  auto res = engine.load_module(kSuite, "round2.test.js");
  INFO(res.js.error);
  REQUIRE(res.js.ok);
  auto summary = engine.run_tests();
  INFO(summary.json);
  CHECK(summary.passed == 7);
  CHECK(summary.failed == 2);
  CHECK(summary.json.find("original-boom") != std::string::npos);
  CHECK(summary.json.find("after-boom") != std::string::npos);
}

TEST_CASE(
    "TestDriver: event exceptions fail tests, microtasks stay isolated and queryByTestId uses "
    "index") {
  HeadlessEngine engine(std::make_shared<FallbackTextEngine>(), Size{480.0f, 680.0f});
  constexpr const char* kSuite = R"js(
import { test, expect, render, screen, press, advanceTime, emitWsEvent } from "cppsh/testing";
import { element, prop, insert } from "cppsh:rt";

test("throwing onPress fails the test", () => {
  render(() => {
    const v = element("view");
    prop(v, "testID", "boom-btn");
    prop(v, "onPress", () => { throw new Error("press-boom"); });
    return v;
  });
  press(screen.getByTestId("boom-btn"));
});

test("throwing setTimeout callback fails the test", () => {
  render(() => element("view"));
  setTimeout(() => { throw new Error("timer-boom"); }, 10);
  advanceTime(20);
});

test("throwing WebSocket.onmessage fails the test and bad wsIds are safe", () => {
  const ws = new WebSocket("wss://example.test/err");
  render(() => element("view"));
  emitWsEvent(-1, { type: "message", data: "ignored" });
  emitWsEvent(NaN, { type: "message", data: "ignored" });
  emitWsEvent(Infinity, { type: "message", data: "ignored" });
  emitWsEvent(1, { type: "open" });
  ws.onmessage = () => { throw new Error("ws-boom"); };
  emitWsEvent(1, { type: "message", data: "go" });
});

test("sync test microtask runs at the end of the test", () => {
  render(() => element("view"));
  queueMicrotask(() => { globalThis.__leakedMicrotask = true; });
});

test("throwing sync microtask fails its own test", () => {
  render(() => element("view"));
  queueMicrotask(() => { throw new Error("micro-boom"); });
});

test("previous test microtask was drained before this test", () => {
  expect(globalThis.__leakedMicrotask).toBe(true);
  render(() => {
    const v = element("view");
    prop(v, "testID", "real-id");
    return v;
  });
  expect(screen.queryByTestId("real-id").id).toBe(screen.getByTestId("real-id").id);
  expect(screen.queryByTestId("missing-id")).toBeNull();
});
)js";
  auto res = engine.load_module(kSuite, "round3.test.js");
  INFO(res.js.error);
  REQUIRE(res.js.ok);
  auto summary = engine.run_tests();
  INFO(summary.json);
  CHECK(summary.passed == 2);
  CHECK(summary.failed == 4);
  CHECK(summary.json.find("press-boom") != std::string::npos);
  CHECK(summary.json.find("timer-boom") != std::string::npos);
  CHECK(summary.json.find("ws-boom") != std::string::npos);
  CHECK(summary.json.find("micro-boom") != std::string::npos);
}

TEST_CASE("TestDriver: read-only Input typeText and invalid event targets are safe") {
  HeadlessEngine engine(std::make_shared<FallbackTextEngine>(), Size{480.0f, 680.0f});
  constexpr const char* kSuite = R"js(
import { test, expect, render, screen, press, typeText } from "cppsh/testing";
import { element, prop, bindProp, append } from "cppsh:rt";
import { signal } from "cppsh";

test("read-only Input ignores typeText without firing onChangeText", () => {
  const val = signal("fixed");
  let changes = 0;
  render(() => {
    const root = element("view");
    prop(root, "testID", "root");
    const input = element("input");
    prop(input, "testID", "ro");
    prop(input, "editable", false);
    bindProp(input, "value", () => val());
    prop(input, "onChangeText", () => { changes++; });
    append(root, input);
    return root;
  });
  typeText(screen.getByTestId("ro"), "mutated");
  expect(val()).toBe("fixed");
  expect(changes).toBe(0);
});

test("object target without numeric id does not crash", () => {
  render(() => {
    const root = element("view");
    prop(root, "testID", "safe-root");
    return root;
  });
  press({});
  press(null);
  expect(screen.getByTestId("safe-root")).toBeTruthy();
});
)js";
  auto res = engine.load_module(kSuite, "round4.test.js");
  INFO(res.js.error);
  REQUIRE(res.js.ok);
  auto summary = engine.run_tests();
  INFO(summary.json);
  CHECK(summary.passed == 2);
  CHECK(summary.failed == 0);
}

TEST_CASE(
    "TestDriver: TestNode hides text fragments, NaN targets rejected and toEqual distinguishes "
    "null") {
  HeadlessEngine engine(std::make_shared<FallbackTextEngine>(), Size{480.0f, 680.0f});
  constexpr const char* kSuite = R"js(
import { test, expect, render, screen, press } from "cppsh/testing";
import { element, prop, insert } from "cppsh:rt";

test("dynamic text fragment is not exposed as a view child", () => {
  render(() => {
    const t = element("text");
    prop(t, "testID", "label");
    insert(t, () => "hello dynamic");
    return t;
  });
  const label = screen.getByTestId("label");
  expect(label.text).toBe("hello dynamic");
  expect(label.children.length).toBe(0);
  expect(screen.tree().children[0].children.length).toBe(0);
});

test("NaN, Infinity and >=2^32 targets are rejected without hitting root", () => {
  let pressed = false;
  render(() => {
    const v = element("view");
    prop(v, "onPress", () => { pressed = true; });
    return v;
  });
  press(NaN);
  press(Infinity);
  press(2 ** 32);
  press({ id: NaN });
  expect(pressed).toBe(false);
});

test("toEqual distinguishes null, undefined and missing object keys", () => {
  expect(null).not.toEqual(undefined);
  expect({ a: 1 }).not.toEqual({ a: 1, b: undefined });
  expect([1, null]).not.toEqual([1, undefined]);
  expect({ a: 1, b: undefined }).toEqual({ b: undefined, a: 1 });
  expect([NaN, { x: [1, 2] }]).toEqual([NaN, { x: [1, 2] }]);
});
)js";
  auto res = engine.load_module(kSuite, "round5.test.js");
  INFO(res.js.error);
  REQUIRE(res.js.ok);
  auto summary = engine.run_tests();
  INFO(summary.json);
  CHECK(summary.passed == 3);
  CHECK(summary.failed == 0);
}

TEST_CASE("TestDriver: late background async callback after HeadlessEngine destruction is safe") {
  NativeAsyncCallback saved;
  NativeRegistry registry;
  registry.module("host/late")
      .async_fn("hold", [&saved](std::span<const NativeValue>, NativeAsyncCallback done) {
        saved = std::move(done);
      });
  {
    HeadlessEngine engine(
        HeadlessEngine::Options{std::make_shared<FallbackTextEngine>(),
                                std::make_shared<const NativeRegistry>(std::move(registry)),
                                Size{480.0f, 680.0f},
                                {},
                                {},
                                {}});
    auto res = engine.load_module("import { hold } from 'host/late'; hold();", "late.js");
    REQUIRE(res.js.ok);
  }
  REQUIRE(static_cast<bool>(saved));
  std::thread worker(
      [done = std::move(saved)]() mutable { done(NativeAsyncResult::resolve(NativeValue(1))); });
  worker.join();
}

TEST_CASE("TestDriver: PangoTextEngine shapes and queries real text frames") {
  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{480.0f, 680.0f});
  constexpr const char* kSuite = R"js(
import { test, expect, render, screen } from "cppsh/testing";
import { element, prop, insert, append } from "cppsh:rt";
test("real pango layout exposes non-zero frame", () => {
  render(() => {
    const v = element("view");
    const t = element("text");
    prop(t, "testID", "label");
    insert(t, "Hello Pango");
    append(v, t);
    return v;
  });
  const n = screen.getByTestId("label");
  expect(n.frame.width).toBeGreaterThan(0);
  expect(n.frame.height).toBeGreaterThan(0);
});
)js";
  auto res = engine.load_module(kSuite, "pango.test.js");
  INFO(res.js.error);
  REQUIRE(res.js.ok);
  auto summary = engine.run_tests();
  INFO(summary.json);
  CHECK(summary.passed == 1);
  CHECK(summary.failed == 0);
}
