#include "cppsh/core/core.hpp"
#include "cppsh/core/types.hpp"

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
