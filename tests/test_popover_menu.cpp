#include "cppsh/core/core.hpp"
#include "cppsh/engine/engine.hpp"

#include <doctest/doctest.h>

using namespace cppsh;

namespace {

constexpr const char* kPopoverBundle = R"js(
import { mount, signal } from "cppsh";
import { Popover } from "cppsh";
import { popupMenu, closeMenu } from "cppsh/desktop";
import { element, prop, bindProp, append } from "cppsh:rt";

const anchorPos = signal({ x: 20, y: 20 });
const popOpen = signal(true);
const menuLog = signal([]);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300 });

  const anchor = element("view");
  bindProp(anchor, "style", () => ({
    position: "absolute",
    left: anchorPos().x,
    top: anchorPos().y,
    width: 100,
    height: 40,
    backgroundColor: "#222222",
  }));
  prop(anchor, "ref", (el) => { root.anchorEl = el; });
  append(root, anchor);

  const pop = Popover({
    get anchor() { return root.anchorEl; },
    placement: "bottom-start",
    offset: 6,
    get open() { return popOpen(); },
    onDismiss: () => popOpen.set(false),
  });
  // Note: `open` isn't a built-in Overlay prop; conditional mounting controls visibility.
  if (popOpen()) {
    const content = element("view");
    prop(content, "style", { width: 150, height: 80, backgroundColor: "#ffffff", borderRadius: 8 });
    append(pop, content);
  }
  append(root, pop);

  const menuBtn = element("view");
  prop(menuBtn, "style", { width: 80, height: 30 });
  prop(menuBtn, "onPress", () => {
    const mid = popupMenu({
      anchor: root.anchorEl,
      placement: "bottom-start",
      items: [
        { id: "open", label: "Open File", shortcut: "Ctrl+O", onSelect: () => menuLog.update((l) => [...l, "open"]) },
        { type: "separator" },
        { id: "wrap", label: "Word Wrap", checked: true, onSelect: () => menuLog.update((l) => [...l, "wrap"]) },
        {
          id: "more",
          label: "More",
          submenu: [
            { id: "sub-hello", label: "Hello", onSelect: () => menuLog.update((l) => [...l, "sub-hello"]) },
          ],
        },
      ],
      onClose: () => menuLog.update((l) => [...l, "closed"]),
    });
    root.lastMenuId = mid;
  });
  append(root, menuBtn);

  const logView = element("text");
  bindProp(logView, "children", () => menuLog().join(","));
  append(root, logView);

  return root;
});
)js";

}  // namespace

TEST_CASE("Anchored Popover: placement, flip near viewport edge, and clamping") {
  Core core;
  core.set_viewport(Size{400.0f, 300.0f});

  auto build = [&](float ax, float ay, PopoverPlacement placement) {
    Style ov_style;
    OverlayProps ov;
    ov.modal = false;
    ov.backdrop_color = Color::transparent();
    ov.anchor = 2;
    ov.placement = placement;
    ov.offset = 6.0f;

    Style child_style;
    child_style.width = Dimension::points(150.0f);
    child_style.height = Dimension::points(80.0f);

    Style anchor_style;
    anchor_style.position = PositionType::Absolute;
    anchor_style.left = Dimension::points(ax);
    anchor_style.top = Dimension::points(ay);
    anchor_style.width = Dimension::points(100.0f);
    anchor_style.height = Dimension::points(40.0f);

    core.reset();
    core.apply({
        OpCreateElement{2, Tag::View},
        OpInsertChild{kRootNodeId, 2},
        OpSetStyle{2, anchor_style},
        OpCreateElement{3, Tag::Overlay},
        OpSetOverlayProps{3, ov},
        OpInsertChild{2, 3},
        OpCreateElement{4, Tag::View},
        OpSetStyle{4, child_style},
        OpInsertChild{3, 4},
    });
    auto batch = core.commit();
    return batch;
  };

  auto batch = build(20.0f, 20.0f, PopoverPlacement::BottomStart);
  auto pf = core.node_frame(3);
  REQUIRE(pf.has_value());
  CHECK(pf->x == doctest::Approx(20.0f));
  CHECK(pf->y == doctest::Approx(66.0f));
  CHECK(pf->width == doctest::Approx(150.0f));
  CHECK(pf->height == doctest::Approx(80.0f));
  // Child is at (0,0) inside the popover view.
  auto cf = core.node_frame(4);
  REQUIRE(cf.has_value());
  CHECK(cf->x == doctest::Approx(0.0f));
  CHECK(cf->y == doctest::Approx(0.0f));

  // Near bottom edge: bottom-start (20+40+6 = 66, 66+80=146 fits) -> use y=220 so below overflows.
  build(20.0f, 220.0f, PopoverPlacement::BottomStart);
  pf = core.node_frame(3);
  REQUIRE(pf.has_value());
  CHECK(pf->y == doctest::Approx(220.0f - 6.0f - 80.0f));  // flipped above anchor

  // Near right edge: x=380 clamps to 400 - 8 - 150 = 242.
  build(380.0f, 20.0f, PopoverPlacement::BottomStart);
  pf = core.node_frame(3);
  REQUIRE(pf.has_value());
  CHECK(pf->x == doctest::Approx(242.0f));

  // Bottom-end aligns popover's right edge with anchor's right edge.
  build(200.0f, 20.0f, PopoverPlacement::BottomEnd);
  pf = core.node_frame(3);
  REQUIRE(pf.has_value());
  CHECK(pf->x == doctest::Approx(200.0f + 100.0f - 150.0f));  // 150

  // Popover preserves its own padding and repositions reactively when placement changes.
  Style padded_ov;
  padded_ov.padding = Edges{12.0f, 12.0f, 12.0f, 12.0f};
  OverlayProps ov_dyn;
  ov_dyn.modal = false;
  ov_dyn.anchor = 2;
  ov_dyn.placement = PopoverPlacement::BottomStart;
  ov_dyn.offset = 6.0f;
  core.apply({OpSetStyle{3, padded_ov}, OpSetOverlayProps{3, ov_dyn}});
  (void)core.commit();
  pf = core.node_frame(3);
  cf = core.node_frame(4);
  REQUIRE(pf.has_value());
  REQUIRE(cf.has_value());
  CHECK(pf->width == doctest::Approx(174.0f));   // 150 + 12*2
  CHECK(pf->height == doctest::Approx(104.0f));  // 80 + 12*2
  CHECK(cf->x == doctest::Approx(12.0f));
  CHECK(cf->y == doctest::Approx(12.0f));

  // Changing only placement in OpSetOverlayProps triggers layout & repositions.
  ov_dyn.placement = PopoverPlacement::RightStart;
  core.apply({OpSetOverlayProps{3, ov_dyn}});
  (void)core.commit();
  pf = core.node_frame(3);
  REQUIRE(pf.has_value());
  // Anchor is at x=200, w=100 -> right is 306, but 306+174 > 392, so flips to left: 200-6-174 = 20.
  CHECK(pf->x == doctest::Approx(20.0f));
  CHECK(pf->y == doctest::Approx(20.0f));
}

TEST_CASE("Popover + popupMenu JS bindings: show, select, submenu, and close callbacks") {
  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kPopoverBundle, "popover.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  // Find the non-modal popover overlay and its 150x80 frame.
  bool saw_popover_frame = false;
  for (const auto& item : init.batch.items) {
    if (auto* f = std::get_if<MountSetFrame>(&item)) {
      if (std::fabs(f->frame.x - 20.0f) < 0.1f && std::fabs(f->frame.y - 66.0f) < 0.1f &&
          std::fabs(f->frame.width - 150.0f) < 0.1f) {
        saw_popover_frame = true;
      }
    }
  }
  CHECK(saw_popover_frame);

  // Press the menu button to invoke popupMenu().
  NodeId menu_btn = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) menu_btn = m->id;
    }
  }
  REQUIRE(menu_btn != kInvalidNodeId);

  auto pressed = engine.dispatch_press(menu_btn);
  REQUIRE_MESSAGE(pressed.js.ok, pressed.js.error);
  const MountShowMenu* shown = nullptr;
  for (const auto& item : pressed.batch.items) {
    if (auto* sm = std::get_if<MountShowMenu>(&item)) shown = sm;
  }
  REQUIRE(shown != nullptr);
  REQUIRE(shown->options->items.size() == 4);
  CHECK(shown->options->items[0].id == "open");
  CHECK(shown->options->items[0].shortcut == "Ctrl+O");
  CHECK(shown->options->items[1].kind == MenuItemKind::Separator);
  CHECK(shown->options->items[2].checked);
  REQUIRE(shown->options->items[3].submenu.size() == 1);
  CHECK(shown->options->items[3].submenu[0].id == "sub-hello");

  uint64_t menu_id = shown->menu_id;
  auto sel1 = engine.dispatch_menu_select(menu_id, "open");
  CHECK(sel1.batch.items.empty() == false);
  auto sel2 = engine.dispatch_menu_select(menu_id, "sub-hello");
  CHECK(sel2.batch.items.empty() == false);
  auto closed = engine.dispatch_menu_close(menu_id);
  CHECK(closed.batch.items.empty() == false);

  // After close, handlers are released: selecting again is a no-op.
  auto after = engine.dispatch_menu_select(menu_id, "open");
  CHECK(after.batch.items.empty());
}

TEST_CASE("Popover respects dismissOnOutsidePress=false and popupMenu auto-ids stay unique across submenus") {
  constexpr const char* kEdgeJs = R"js(
import { mount, Popover } from "cppsh";
import { popupMenu } from "cppsh/desktop";
import { element, prop, append } from "cppsh:rt";

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 300, height: 200 });
  const pop = Popover({ dismissOnOutsidePress: false });
  append(root, pop);
  popupMenu({
    x: 10,
    y: 10,
    items: [
      { label: "Top First", onSelect: () => {} },
      { label: "Sub", submenu: [{ label: "Sub First", onSelect: () => {} }] },
    ],
  });
  return root;
});
)js";
  HeadlessEngine engine(nullptr, Size{300.0f, 200.0f});
  auto init = engine.load_module(kEdgeJs, "edge_popover.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  bool saw_overlay_props = false;
  const MountShowMenu* shown = nullptr;
  for (const auto& item : init.batch.items) {
    if (auto* ov = std::get_if<MountSetOverlayProps>(&item)) {
      CHECK_FALSE(ov->props.modal);
      CHECK_FALSE(ov->props.dismiss_on_outside_press);
      saw_overlay_props = true;
    }
    if (auto* sm = std::get_if<MountShowMenu>(&item)) shown = sm;
  }
  CHECK(saw_overlay_props);
  REQUIRE(shown != nullptr);
  REQUIRE(shown->options->items.size() == 2);
  REQUIRE(shown->options->items[1].submenu.size() == 1);
  CHECK(shown->options->items[0].id != shown->options->items[1].submenu[0].id);
}
