#include "cppsh/core/core.hpp"
#include "cppsh/core/types.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <doctest/doctest.h>

using namespace cppsh;

TEST_CASE("Color::parse supports hex and rgba formats") {
  auto c6 = Color::parse("#cf222e");
  REQUIRE(c6.has_value());
  CHECK(c6->r == doctest::Approx(207.0f / 255.0f));
  CHECK(c6->g == doctest::Approx(34.0f / 255.0f));
  CHECK(c6->b == doctest::Approx(46.0f / 255.0f));
  CHECK(c6->a == doctest::Approx(1.0f));

  auto c3 = Color::parse("#fff");
  REQUIRE(c3.has_value());
  CHECK(*c3 == Color::white());

  auto c_rgba = Color::parse("rgba(255, 0, 128, 0.5)");
  REQUIRE(c_rgba.has_value());
  CHECK(c_rgba->r == doctest::Approx(1.0f));
  CHECK(c_rgba->g == doctest::Approx(0.0f));
  CHECK(c_rgba->b == doctest::Approx(128.0f / 255.0f));
  CHECK(c_rgba->a == doctest::Approx(0.5f));

  CHECK(Color::parse("transparent") == Color::transparent());
  CHECK_FALSE(Color::parse("not-a-color").has_value());
}

TEST_CASE("Core: flexbox layout and minimal MountBatch diffing") {
  Core core;
  core.set_viewport(Size{400.0f, 300.0f});

  Style container;
  container.flex = 1.0f;
  container.padding.top = 20.0f;
  container.padding.left = 10.0f;
  container.gap = 8.0f;
  container.view.background_color = *Color::parse("#f4f5f7");

  Style box;
  box.height = Dimension::points(40.0f);
  box.view.background_color = Color::white();

  core.apply({
      OpCreateElement{2, Tag::View},
      OpSetStyle{2, container},
      OpCreateElement{3, Tag::View},
      OpSetStyle{3, box},
      OpCreateElement{4, Tag::View},
      OpSetStyle{4, box},
      OpInsertChild{2, 3, kInvalidNodeId},
      OpInsertChild{2, 4, kInvalidNodeId},
      OpInsertChild{kRootNodeId, 2, kInvalidNodeId},
  });

  MountBatch b1 = core.commit();
  CHECK_FALSE(b1.empty());

  auto f2 = core.node_frame(2);
  auto f3 = core.node_frame(3);
  auto f4 = core.node_frame(4);
  REQUIRE(f2.has_value());
  REQUIRE(f3.has_value());
  REQUIRE(f4.has_value());

  CHECK(f2->width == doctest::Approx(400.0f));
  CHECK(f2->height == doctest::Approx(300.0f));
  CHECK(f3->x == doctest::Approx(10.0f));
  CHECK(f3->y == doctest::Approx(20.0f));
  CHECK(f3->height == doctest::Approx(40.0f));
  CHECK(f4->y == doctest::Approx(68.0f));  // 20 + 40 + gap(8)

  // Second commit with no changes must emit ZERO mount items!
  MountBatch b2 = core.commit();
  CHECK(b2.empty());
}

TEST_CASE("Core: nested Text spans flatten into single PreparedText") {
  Core core;
  core.set_viewport(Size{400.0f, 300.0f});

  Style outer_style;
  outer_style.font_size = 14.0f;
  outer_style.color = *Color::parse("#6e7781");

  Style inner_style;
  inner_style.font_weight = FontWeight::Bold;
  inner_style.color = *Color::parse("#1f2328");

  core.apply({
      OpCreateElement{2, Tag::Text},
      OpSetStyle{2, outer_style},
      OpCreateText{3, "Recent values: "},
      OpCreateElement{4, Tag::Text},
      OpSetStyle{4, inner_style},
      OpCreateText{5, "3"},
      OpInsertChild{4, 5, kInvalidNodeId},
      OpInsertChild{2, 3, kInvalidNodeId},
      OpInsertChild{2, 4, kInvalidNodeId},
      OpInsertChild{kRootNodeId, 2, kInvalidNodeId},
  });

  MountBatch b = core.commit();
  CHECK(core.node_plain_text(2) == "Recent values: 3");

  // Only node 2 should be created as a native ViewKind::Text (node 4 is an inline span!)
  int created_views = 0;
  std::shared_ptr<const PreparedText> text_payload;
  for (const auto& item : b.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      ++created_views;
      CHECK(c->id == 2);
      CHECK(c->kind == ViewKind::Text);
    }
    if (auto* t = std::get_if<MountSetTextLayout>(&item)) {
      text_payload = t->layout;
    }
  }
  CHECK(created_views == 1);
  REQUIRE(text_payload != nullptr);
  REQUIRE(text_payload->content.spans.size() == 2);
  CHECK(text_payload->content.spans[0].text == "Recent values: ");
  CHECK(text_payload->content.spans[0].style.font_weight == FontWeight::Normal);
  CHECK(text_payload->content.spans[1].text == "3");
  CHECK(text_payload->content.spans[1].style.font_weight == FontWeight::Bold);
  CHECK(text_payload->content.spans[1].style.font_size == doctest::Approx(14.0f));  // inherited!

  // Update inner text fragment -> only SetTextLayout (and frame if width changed) emitted
  core.apply({OpSetText{5, "12"}});
  MountBatch b2 = core.commit();
  CHECK(core.node_plain_text(2) == "Recent values: 12");
  CHECK_FALSE(b2.empty());
}

TEST_CASE("Core: Scroll measures content unconstrained while viewport stays bounded") {
  Core core;
  core.set_viewport(Size{300.0f, 120.0f});

  Style scroll_style;
  scroll_style.flex = 1.0f;
  scroll_style.padding.top = 10.0f;
  scroll_style.padding.bottom = 10.0f;
  scroll_style.gap = 10.0f;

  Style row_style;
  row_style.height = Dimension::points(50.0f);

  core.apply({
      OpCreateElement{2, Tag::Scroll},
      OpSetStyle{2, scroll_style},
      OpCreateElement{3, Tag::View},
      OpSetStyle{3, row_style},
      OpCreateElement{4, Tag::View},
      OpSetStyle{4, row_style},
      OpCreateElement{5, Tag::View},
      OpSetStyle{5, row_style},
      OpInsertChild{2, 3, kInvalidNodeId},
      OpInsertChild{2, 4, kInvalidNodeId},
      OpInsertChild{2, 5, kInvalidNodeId},
      OpInsertChild{kRootNodeId, 2, kInvalidNodeId},
  });

  MountBatch b = core.commit();
  auto scroll_frame = core.node_frame(2);
  auto content_sz = core.node_scroll_content_size(2);
  REQUIRE(scroll_frame.has_value());
  REQUIRE(content_sz.has_value());

  CHECK(scroll_frame->height == doctest::Approx(120.0f));
  // 10(padTop) + 50 + 10(gap) + 50 + 10(gap) + 50 + 10(padBottom) = 190
  CHECK(content_sz->height == doctest::Approx(190.0f));
  CHECK(core.node_frame(5)->y == doctest::Approx(130.0f));

  // Core::reset destroys all mounted descendants cleanly in the next commit
  core.reset();
  MountBatch reset_batch = core.commit();
  int destroys = 0;
  for (const auto& item : reset_batch.items) {
    if (std::holds_alternative<MountDestroyView>(item)) ++destroys;
  }
  CHECK(destroys == 4);
  CHECK_FALSE(core.node_exists(2));
  CHECK(core.node_exists(kRootNodeId));
}

TEST_CASE("Core: Scroll hugs its content when auto height is capped by maxHeight") {
  Core core;
  core.set_viewport(Size{300.0f, 600.0f});

  Style root_style;
  root_style.flex = 1.0f;
  root_style.flex_direction = FlexDirection::Column;

  Style card_style;
  card_style.width = Dimension::points(260.0f);
  card_style.flex_direction = FlexDirection::Column;

  Style scroll_style;
  scroll_style.max_height = Dimension::points(100.0f);

  Style row_style;
  row_style.height = Dimension::points(40.0f);

  core.apply({
      OpCreateElement{2, Tag::View},
      OpSetStyle{2, root_style},
      OpCreateElement{3, Tag::View},
      OpSetStyle{3, card_style},
      OpCreateElement{4, Tag::Scroll},
      OpSetStyle{4, scroll_style},
      OpInsertChild{3, 4, kInvalidNodeId},
      OpInsertChild{2, 3, kInvalidNodeId},
      OpInsertChild{kRootNodeId, 2, kInvalidNodeId},
  });
  for (NodeId i = 0; i < 5; ++i) {
    NodeId row = static_cast<NodeId>(10 + i);
    core.apply({OpCreateElement{row, Tag::View}, OpSetStyle{row, row_style},
                OpInsertChild{4, row, kInvalidNodeId}});
  }

  core.commit();
  REQUIRE(core.node_frame(4).has_value());
  CHECK(core.node_frame(4)->height == doctest::Approx(100.0f));  // 5*40=200 clamped
  CHECK(core.node_scroll_content_size(4)->height == doctest::Approx(200.0f));

  // Shrink content below the clamp -> the scroll hugs it again.
  Style small_row;
  small_row.height = Dimension::points(10.0f);
  core.apply({OpSetStyle{10, small_row}, OpSetStyle{11, small_row}, OpSetStyle{12, small_row},
              OpSetStyle{13, small_row}, OpSetStyle{14, small_row}});
  core.commit();
  CHECK(core.node_frame(4)->height == doctest::Approx(50.0f));
  CHECK(core.node_scroll_content_size(4)->height == doctest::Approx(50.0f));

  // Grow back past the clamp.
  core.apply({OpSetStyle{10, row_style}, OpSetStyle{11, row_style}, OpSetStyle{12, row_style},
              OpSetStyle{13, row_style}, OpSetStyle{14, row_style}});
  core.commit();
  CHECK(core.node_frame(4)->height == doctest::Approx(100.0f));

  // A plain (unclamped) auto-height scroll still needs explicit height/flex: it stays 0.
  Style no_clamp = scroll_style;
  no_clamp.max_height = Dimension{};
  core.apply({OpSetStyle{4, no_clamp}});
  core.commit();
  CHECK(core.node_frame(4)->height == doctest::Approx(0.0f));
}

TEST_CASE("Core: position absolute, zIndex ordering, and zero-layout color recolor") {
  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  Core core(pango);
  core.set_viewport(Size{400.0f, 300.0f});

  Style container;
  container.flex = 1.0f;

  Style back_box;
  back_box.position = PositionType::Absolute;
  back_box.top = Dimension::points(12.0f);
  back_box.left = Dimension::points(24.0f);
  back_box.width = Dimension::points(100.0f);
  back_box.height = Dimension::points(50.0f);
  back_box.z_index = 10;

  Style front_box;
  front_box.position = PositionType::Absolute;
  front_box.top = Dimension::points(0.0f);
  front_box.left = Dimension::points(0.0f);
  front_box.width = Dimension::points(80.0f);
  front_box.height = Dimension::points(40.0f);
  front_box.z_index = 2;

  Style text_style;
  text_style.font_size = 18.0f;
  text_style.line_height = 30.0f;
  text_style.color = *Color::parse("#111111");

  core.apply({
      OpCreateElement{2, Tag::View},
      OpSetStyle{2, container},
      OpCreateElement{3, Tag::View},
      OpSetStyle{3, back_box},
      OpCreateElement{4, Tag::View},
      OpSetStyle{4, front_box},
      OpCreateElement{5, Tag::Text},
      OpSetStyle{5, text_style},
      OpCreateText{6, "Hello GskTextNode"},
      OpInsertChild{5, 6, kInvalidNodeId},
      OpInsertChild{2, 3, kInvalidNodeId},
      OpInsertChild{2, 4, kInvalidNodeId},
      OpInsertChild{2, 5, kInvalidNodeId},
      OpInsertChild{kRootNodeId, 2, kInvalidNodeId},
  });

  MountBatch b1 = core.commit();
  auto f3 = core.node_frame(3);
  auto f5 = core.node_frame(5);
  REQUIRE(f3.has_value());
  REQUIRE(f5.has_value());
  CHECK(f3->x == doctest::Approx(24.0f));
  CHECK(f3->y == doctest::Approx(12.0f));
  CHECK(f5->height >= 28.0f);  // lineHeight=30 applied in Pango!

  // Check zIndex stacking order: node 5 (z=0), node 4 (z=2), node 3 (z=10)
  std::vector<NodeId> inserted_order;
  std::shared_ptr<const PreparedText> first_text;
  for (const auto& item : b1.items) {
    if (auto* ins = std::get_if<MountInsertView>(&item)) {
      if (ins->parent == 2) inserted_order.push_back(ins->child);
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      first_text = tl->layout;
    }
  }
  REQUIRE(inserted_order == std::vector<NodeId>{5, 4, 3});
  REQUIRE(first_text != nullptr);
  CHECK(first_text->has_shaped_runs);
  CHECK_FALSE(first_text->runs.empty());

  // Color-only change on text -> recolor fast path, ZERO frame items emitted!
  text_style.color = *Color::parse("#ff0000");
  core.apply({OpSetStyle{5, text_style}});
  MountBatch b2 = core.commit();
  int frame_items = 0;
  int text_items = 0;
  std::shared_ptr<const PreparedText> recolored;
  for (const auto& item : b2.items) {
    if (std::holds_alternative<MountSetFrame>(item)) ++frame_items;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      ++text_items;
      recolored = tl->layout;
    }
  }
  CHECK(frame_items == 0);
  CHECK(text_items == 1);
  REQUIRE(recolored != nullptr);
  REQUIRE_FALSE(recolored->runs.empty());
  CHECK(recolored->runs[0].color.r == doctest::Approx(1.0f));
  CHECK(recolored->runs[0].color.g == doctest::Approx(0.0f));
}
