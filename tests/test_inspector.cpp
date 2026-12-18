#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>

#include "cppsh/engine/engine.hpp"

using namespace cppsh;

TEST_CASE(
    "Inspector: snapshot captures hierarchy, styles, scroll-adjusted viewport frames and hit "
    "test") {
  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, insert, append } from "cppsh:rt";

const label = signal("hello");

mount(() => {
  const root = element("view");
  prop(root, "testID", "root");
  prop(root, "style", { width: 400, height: 300, padding: 10 });

  const sc = element("scroll");
  prop(sc, "testID", "scroller");
  prop(sc, "style", { width: 380, height: 120 });
  prop(sc, "smoothWheel", false);

  const content = element("view");
  prop(content, "style", { width: 380, height: 400 });

  const card = element("view");
  prop(card, "testID", "card");
  prop(card, "style", { width: 200, height: 80, marginTop: 40, backgroundColor: "#112233", padding: 8 });

  const txt = element("text");
  prop(txt, "testID", "card-label");
  prop(txt, "onPress", () => label.set("clicked"));
  insert(txt, () => label());

  const passthrough = element("view");
  prop(passthrough, "testID", "ghost");
  prop(passthrough, "style", {
    position: "absolute", top: 20, left: 20, width: 100, height: 60,
    pointerEvents: "none", backgroundColor: "#ff0000"
  });

  append(txt, "");
  append(card, txt);
  append(content, card);
  append(content, passthrough);
  append(sc, content);
  append(root, sc);
  return root;
});
)js";
  REQUIRE(engine.load_module(kBundle).js.ok);

  auto snap = engine.inspect_tree();
  REQUIRE(snap != nullptr);
  CHECK(snap->nodes.size() >= 5);
  const auto* root = snap->find(kRootNodeId);
  REQUIRE(root != nullptr);
  CHECK(root->tag == Tag::View);

  const auto* card = [&]() -> const InspectedNode* {
    for (const auto& n : snap->nodes) {
      if (n.test_id && *n.test_id == "card") return &n;
    }
    return nullptr;
  }();
  REQUIRE(card != nullptr);
  CHECK(card->frame.y == doctest::Approx(40.0f));
  CHECK(card->style.padding.top == doctest::Approx(8.0f));
  NodeId card_id = card->id;

  // Scroll down by 30px: parent-relative frame stays at y=40, viewport frame moves up to y=20.
  NodeId sc_id = kInvalidNodeId;
  for (const auto& n : snap->nodes) {
    if (n.test_id && *n.test_id == "scroller") sc_id = n.id;
  }
  REQUIRE(sc_id != kInvalidNodeId);
  REQUIRE(engine.dispatch_scroll(sc_id, ScrollMetrics{0.0f, 30.0f}).js.ok);

  snap = engine.inspect_tree();
  card = snap->find(card_id);
  REQUIRE(card != nullptr);
  CHECK(card->frame.y == doctest::Approx(40.0f));
  CHECK(card->viewport_frame.y == doctest::Approx(20.0f));

  // Ghost overlay has pointerEvents:none, so hit-testing skips it and lands on the deepest
  // element under the cursor (the text label), while the card's padding hits the card itself.
  NodeId hit = snap->hit_test(50.0f, 40.0f);
  CHECK(hit == card->children.front());
  CHECK(snap->hit_test(card->viewport_frame.x + 3.0f, card->viewport_frame.y + 3.0f) == card->id);

  // Clicking the label updates reactive text and the next snapshot reflects it.
  NodeId label_id = card->children.front();
  REQUIRE(engine.dispatch_press(label_id).js.ok);
  snap = engine.inspect_tree();
  const auto* label_node = snap->find(label_id);
  REQUIRE(label_node != nullptr);
  CHECK(label_node->text == "clicked");

  std::string json = snap->to_json();
  CHECK(json.find("\"tag\":\"scroll\"") != std::string::npos);
  CHECK(json.find("\"testID\":\"card\"") != std::string::npos);
  CHECK(json.find("\"backgroundColor\":\"#112233\"") != std::string::npos);
}

TEST_CASE("Inspector: dual-thread Engine pushes snapshots when DevTools is enabled") {
  std::mutex mu;
  std::condition_variable cv;
  std::shared_ptr<const InspectionSnapshot> latest;

  Engine::Config cfg;
  cfg.initial_viewport = Size{320.0f, 200.0f};
  cfg.on_snapshot = [&](std::shared_ptr<const InspectionSnapshot> snap) {
    {
      std::lock_guard lock(mu);
      latest = std::move(snap);
    }
    cv.notify_all();
  };
  Engine engine(std::move(cfg));
  engine.load_module(R"js(
import { mount } from "cppsh";
import { element, prop } from "cppsh:rt";
mount(() => {
  const v = element("view");
  prop(v, "testID", "live");
  prop(v, "style", { width: 100, height: 50 });
  return v;
});
)js");
  engine.set_devtools_enabled(true);

  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(2),
                        [&]() { return latest && !latest->nodes.empty(); }));
    CHECK(latest->nodes.back().test_id == "live");
  }

  std::shared_ptr<const InspectionSnapshot> once;
  engine.request_snapshot([&](std::shared_ptr<const InspectionSnapshot> snap) {
    {
      std::lock_guard lock(mu);
      once = std::move(snap);
    }
    cv.notify_all();
  });
  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(2), [&]() { return once != nullptr; }));
    CHECK(once->find(kRootNodeId) != nullptr);
  }
  engine.stop();
}
