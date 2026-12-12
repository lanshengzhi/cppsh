#include "cppsh/core/core.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"
#include "cppsh/platform/linux/svg_raster.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using namespace cppsh;

TEST_CASE("Icon and Image: SVG sources, default sizing, and reactive theme tinting without Yoga layout") {
  constexpr const char* kIconBundle = R"js(
import { mount, signal, Icon, Image, View } from "cppsh";
import { element, prop, bindProp, append } from "cppsh:rt";

const darkTheme = signal(false);
const iconSize = signal(20);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 400, height: 300, flexDirection: "row", gap: 8 });

  // 1. <Icon> with inline SVG + dynamic size + reactive style.color tint
  const inlineIcon = element("icon");
  prop(inlineIcon, "source", '<svg viewBox="0 0 24 24"><path d="M5 12h14"/></svg>');
  bindProp(inlineIcon, "size", () => iconSize());
  bindProp(inlineIcon, "style", () => ({
    color: darkTheme() ? "#f8fafc" : "#0f172a",
  }));
  prop(inlineIcon, "onPress", () => darkTheme.update((v) => !v));
  append(root, inlineIcon);

  // 2. <Icon> via host component function with data URI, explicit color prop, and style width/height override
  const dataIcon = Icon({
    source: "data:image/svg+xml;utf8,<svg viewBox='0 0 16 16'><circle cx='8' cy='8' r='6'/></svg>",
    color: "#22c55e",
    size: 16,
    style: { width: 32, height: 28 },
  });
  append(root, dataIcon);

  // 3. <Icon> with relative file path and svg alias prop
  const fileIcon = element("icon");
  prop(fileIcon, "source", "./icons/git-branch.svg");
  prop(fileIcon, "onHoverIn", () => iconSize.set(28));
  append(root, fileIcon);

  // 4. <Image> with inline SVG + tintColor and reactive style.color
  const svgImage = element("image");
  prop(svgImage, "source", { uri: "file:///tmp/demo-logo.svg" });
  prop(svgImage, "resizeMode", "contain");
  bindProp(svgImage, "style", () => ({
    width: 48,
    height: 48,
    color: darkTheme() ? "#38bdf8" : "#0284c7",
  }));
  append(root, svgImage);

  // 5. <Image> with explicit tintColor prop
  const tintedImage = Image({
    source: '<svg viewBox="0 0 10 10"><rect width="10" height="10"/></svg>',
    tintColor: "#ef4444",
    style: { width: 24, height: 24 },
  });
  append(root, tintedImage);

  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{400.0f, 300.0f});
  auto init = engine.load_module(kIconBundle, "/workspace/app/main.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId inline_icon_id = kInvalidNodeId;
  NodeId data_icon_id = kInvalidNodeId;
  NodeId file_icon_id = kInvalidNodeId;
  NodeId svg_image_id = kInvalidNodeId;
  NodeId tinted_image_id = kInvalidNodeId;

  std::optional<IconProps> inline_props;
  std::optional<IconProps> data_props;
  std::optional<IconProps> file_props;
  std::optional<ImageProps> svg_img_props;
  std::optional<ImageProps> tinted_img_props;

  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) inline_icon_id = m->id;
      if (m->mask.has(EventMask::kHoverIn)) file_icon_id = m->id;
    }
    if (auto* ic = std::get_if<MountSetIconProps>(&item)) {
      if (ic->props.source.starts_with("<svg")) {
        inline_props = ic->props;
      } else if (ic->props.source.starts_with("data:image/svg+xml")) {
        data_icon_id = ic->id;
        data_props = ic->props;
      } else if (ic->props.source.ends_with("git-branch.svg")) {
        file_props = ic->props;
      }
    }
    if (auto* im = std::get_if<MountSetImageProps>(&item)) {
      if (im->props.source == "file:///tmp/demo-logo.svg") {
        svg_image_id = im->id;
        svg_img_props = im->props;
      } else if (im->props.source.starts_with("<svg")) {
        tinted_image_id = im->id;
        tinted_img_props = im->props;
      }
    }
  }

  REQUIRE(inline_icon_id != kInvalidNodeId);
  REQUIRE(data_icon_id != kInvalidNodeId);
  REQUIRE(file_icon_id != kInvalidNodeId);
  REQUIRE(svg_image_id != kInvalidNodeId);
  REQUIRE(tinted_image_id != kInvalidNodeId);

  // Verify inline SVG was NOT mangled by base_dir path resolution
  REQUIRE(inline_props.has_value());
  CHECK(inline_props->source == R"(<svg viewBox="0 0 24 24"><path d="M5 12h14"/></svg>)");
  CHECK(inline_props->resize_mode == ResizeMode::Contain);
  CHECK(inline_props->size == doctest::Approx(20.0f));
  REQUIRE(inline_props->tint_color.has_value());
  CHECK(*inline_props->tint_color == *Color::parse("#0f172a"));

  // Frame uses `size` prop (20x20)
  auto f_inline = engine.core().node_frame(inline_icon_id);
  REQUIRE(f_inline.has_value());
  CHECK(f_inline->width == doctest::Approx(20.0f));
  CHECK(f_inline->height == doctest::Approx(20.0f));

  // Verify data URI preserved, explicit color prop applied, and style.width/height overrides size
  REQUIRE(data_props.has_value());
  CHECK(data_props->source ==
        "data:image/svg+xml;utf8,<svg viewBox='0 0 16 16'><circle cx='8' cy='8' r='6'/></svg>");
  REQUIRE(data_props->tint_color.has_value());
  CHECK(*data_props->tint_color == *Color::parse("#22c55e"));
  auto f_data = engine.core().node_frame(data_icon_id);
  REQUIRE(f_data.has_value());
  CHECK(f_data->width == doctest::Approx(32.0f));
  CHECK(f_data->height == doctest::Approx(28.0f));

  // Verify relative file path WAS resolved against base_dir and default icon size is 16x16
  REQUIRE(file_props.has_value());
  CHECK(file_props->source == "/workspace/app/icons/git-branch.svg");
  CHECK_FALSE(file_props->tint_color.has_value());
  auto f_file = engine.core().node_frame(file_icon_id);
  REQUIRE(f_file.has_value());
  CHECK(f_file->width == doctest::Approx(16.0f));
  CHECK(f_file->height == doctest::Approx(16.0f));

  // Verify Image file:// URI preserved and style.color tint applied
  REQUIRE(svg_img_props.has_value());
  CHECK(svg_img_props->source == "file:///tmp/demo-logo.svg");
  CHECK(svg_img_props->resize_mode == ResizeMode::Contain);
  REQUIRE(svg_img_props->tint_color.has_value());
  CHECK(*svg_img_props->tint_color == *Color::parse("#0284c7"));

  // Verify Image explicit tintColor prop and inline SVG preserved
  REQUIRE(tinted_img_props.has_value());
  CHECK(tinted_img_props->source == R"(<svg viewBox="0 0 10 10"><rect width="10" height="10"/></svg>)");
  REQUIRE(tinted_img_props->tint_color.has_value());
  CHECK(*tinted_img_props->tint_color == *Color::parse("#ef4444"));

  // Toggle darkTheme via onPress: MUST update both Icon and Image tints with ZERO Yoga layout!
  auto theme_turn = engine.dispatch_press(inline_icon_id);
  REQUIRE_MESSAGE(theme_turn.js.ok, theme_turn.js.error);

  int frame_updates = 0;
  std::optional<Color> new_icon_tint;
  std::optional<Color> new_img_tint;
  for (const auto& item : theme_turn.batch.items) {
    if (std::holds_alternative<MountSetFrame>(item)) ++frame_updates;
    if (auto* ic = std::get_if<MountSetIconProps>(&item)) {
      if (ic->id == inline_icon_id) new_icon_tint = ic->props.tint_color;
    }
    if (auto* im = std::get_if<MountSetImageProps>(&item)) {
      if (im->id == svg_image_id) new_img_tint = im->props.tint_color;
    }
  }
  CHECK(frame_updates == 0);
  REQUIRE(new_icon_tint.has_value());
  CHECK(*new_icon_tint == *Color::parse("#f8fafc"));
  REQUIRE(new_img_tint.has_value());
  CHECK(*new_img_tint == *Color::parse("#38bdf8"));

  // Dynamic size change via onHoverIn: updates layout frame to 28x28
  auto size_turn = engine.dispatch_hover_in(file_icon_id);
  REQUIRE_MESSAGE(size_turn.js.ok, size_turn.js.error);
  auto f_inline_resized = engine.core().node_frame(inline_icon_id);
  REQUIRE(f_inline_resized.has_value());
  CHECK(f_inline_resized->width == doctest::Approx(28.0f));
  CHECK(f_inline_resized->height == doctest::Approx(28.0f));
}

TEST_CASE("SVG rasterizer: source detection, HiDPI scaling, data/file URIs, and pixel output") {
  using namespace cppsh::linux_platform;

  // Source classification
  CHECK(is_svg_source("<svg viewBox='0 0 24 24'></svg>"));
  CHECK(is_svg_source("  \n<?xml version=\"1.0\"?><svg viewBox=\"0 0 16 16\"></svg>"));
  CHECK(is_svg_source("data:image/svg+xml;utf8,<svg></svg>"));
  CHECK(is_svg_source("data:image/svg+xml;base64,PHN2Zz48L3N2Zz4="));
  CHECK(is_svg_source("/usr/share/icons/test.svg"));
  CHECK(is_svg_source("file:///tmp/my-icon.SVG?v=2#layer1"));
  CHECK(is_svg_source("relative/icon.svgz"));
  CHECK_FALSE(is_svg_source(""));
  CHECK_FALSE(is_svg_source("/tmp/avatar.png"));
  CHECK_FALSE(is_svg_source("data:image/png;base64,iVBORw0KGgo="));

  // Cache key varies cleanly with dimensions, scale, resize mode, and source
  const std::string kStrokeSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="4"><line x1="2" y1="12" x2="22" y2="12"/></svg>)";
  std::string k1x = make_svg_texture_cache_key(kStrokeSvg, 24.0f, 24.0f, 1.0f, ResizeMode::Contain);
  std::string k2x = make_svg_texture_cache_key(kStrokeSvg, 24.0f, 24.0f, 2.0f, ResizeMode::Contain);
  std::string k15x = make_svg_texture_cache_key(kStrokeSvg, 24.0f, 24.0f, 1.5f, ResizeMode::Contain);
  std::string k48 = make_svg_texture_cache_key(kStrokeSvg, 48.0f, 48.0f, 1.0f, ResizeMode::Contain);
  std::string kStretch =
      make_svg_texture_cache_key(kStrokeSvg, 24.0f, 24.0f, 1.0f, ResizeMode::Stretch);
  CHECK(k1x != k2x);
  CHECK(k1x != k15x);
  CHECK(k2x != k15x);
  CHECK(k1x != k48);
  CHECK(k1x != kStretch);

  auto download_rgba = [](GdkTexture* tex) -> std::vector<uint8_t> {
    int w = gdk_texture_get_width(tex);
    int h = gdk_texture_get_height(tex);
    std::vector<uint8_t> buf(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
    gdk_texture_download(tex, buf.data(), static_cast<gsize>(w) * 4u);
    return buf;
  };

  // Inline viewBox-only SVG with currentColor stroke rasterizes sharply at 1x, 1.5x, 2x
  std::string err;
  GdkTexture* t1x = rasterize_svg_to_texture(kStrokeSvg, 24.0f, 24.0f, 1.0f, ResizeMode::Contain, &err);
  REQUIRE_MESSAGE(t1x != nullptr, err);
  CHECK(gdk_texture_get_width(t1x) == 24);
  CHECK(gdk_texture_get_height(t1x) == 24);
  {
    auto px = download_rgba(t1x);
    // Top-left corner (0, 0) must be transparent (alpha == 0)
    CHECK(px[3] == 0);
    // Center pixel (12, 12) lies directly on the horizontal stroke (alpha > 200)
    size_t center_idx = (12u * 24u + 12u) * 4u;
    CHECK(px[center_idx + 3] > 200);
  }
  g_object_unref(t1x);

  GdkTexture* t2x = rasterize_svg_to_texture(kStrokeSvg, 24.0f, 24.0f, 2.0f, ResizeMode::Contain, &err);
  REQUIRE_MESSAGE(t2x != nullptr, err);
  CHECK(gdk_texture_get_width(t2x) == 48);
  CHECK(gdk_texture_get_height(t2x) == 48);
  g_object_unref(t2x);

  GdkTexture* t15x = rasterize_svg_to_texture(kStrokeSvg, 24.0f, 24.0f, 1.5f, ResizeMode::Contain, &err);
  REQUIRE_MESSAGE(t15x != nullptr, err);
  CHECK(gdk_texture_get_width(t15x) == 36);
  CHECK(gdk_texture_get_height(t15x) == 36);
  g_object_unref(t15x);

  // Aspect-ratio 2:1 SVG inside 40x40 logical container at 2x across all ResizeModes
  const std::string kRectSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 50"><rect width="100" height="50" fill="#ff0000"/></svg>)";
  GdkTexture* t_contain =
      rasterize_svg_to_texture(kRectSvg, 40.0f, 40.0f, 2.0f, ResizeMode::Contain, &err);
  REQUIRE_MESSAGE(t_contain != nullptr, err);
  CHECK(gdk_texture_get_width(t_contain) == 80);
  CHECK(gdk_texture_get_height(t_contain) == 40);
  g_object_unref(t_contain);

  GdkTexture* t_cover =
      rasterize_svg_to_texture(kRectSvg, 40.0f, 40.0f, 2.0f, ResizeMode::Cover, &err);
  REQUIRE_MESSAGE(t_cover != nullptr, err);
  CHECK(gdk_texture_get_width(t_cover) == 160);
  CHECK(gdk_texture_get_height(t_cover) == 80);
  g_object_unref(t_cover);

  GdkTexture* t_stretch =
      rasterize_svg_to_texture(kRectSvg, 40.0f, 40.0f, 2.0f, ResizeMode::Stretch, &err);
  REQUIRE_MESSAGE(t_stretch != nullptr, err);
  CHECK(gdk_texture_get_width(t_stretch) == 80);
  CHECK(gdk_texture_get_height(t_stretch) == 80);
  g_object_unref(t_stretch);

  GdkTexture* t_center =
      rasterize_svg_to_texture(kRectSvg, 40.0f, 40.0f, 2.0f, ResizeMode::Center, &err);
  REQUIRE_MESSAGE(t_center != nullptr, err);
  CHECK(gdk_texture_get_width(t_center) == 200);
  CHECK(gdk_texture_get_height(t_center) == 100);
  g_object_unref(t_center);

  // Percent-encoded UTF-8 data URI
  const std::string kUtf8Uri =
      "data:image/svg+xml;utf8,%3Csvg%20xmlns%3D%22http%3A%2F%2Fwww.w3.org%2F2000%2Fsvg%22%20viewBox%3D%220%200%2016%2016%22%3E%3Ccircle%20cx%3D%228%22%20cy%3D%228%22%20r%3D%227%22%20fill%3D%22%2300ff00%22%2F%3E%3C%2Fsvg%3E";
  GdkTexture* t_utf8 = rasterize_svg_to_texture(kUtf8Uri, 16.0f, 16.0f, 2.0f, ResizeMode::Contain, &err);
  REQUIRE_MESSAGE(t_utf8 != nullptr, err);
  CHECK(gdk_texture_get_width(t_utf8) == 32);
  CHECK(gdk_texture_get_height(t_utf8) == 32);
  g_object_unref(t_utf8);

  // Base64 data URI
  gchar* b64 = g_base64_encode(reinterpret_cast<const guchar*>(kRectSvg.data()), kRectSvg.size());
  std::string b64_uri = std::string("data:image/svg+xml;base64,") + b64;
  g_free(b64);
  GdkTexture* t_b64 = rasterize_svg_to_texture(b64_uri, 20.0f, 10.0f, 2.0f, ResizeMode::Contain, &err);
  REQUIRE_MESSAGE(t_b64 != nullptr, err);
  CHECK(gdk_texture_get_width(t_b64) == 40);
  CHECK(gdk_texture_get_height(t_b64) == 20);
  g_object_unref(t_b64);

  // File path & file:// URI
  auto tmp_path = std::filesystem::temp_directory_path() / "cppsh_test_svg_icon.svg";
  {
    std::ofstream ofs(tmp_path, std::ios::binary);
    ofs << kStrokeSvg;
  }
  GdkTexture* t_file =
      rasterize_svg_to_texture(tmp_path.string(), 24.0f, 24.0f, 2.0f, ResizeMode::Contain, &err);
  REQUIRE_MESSAGE(t_file != nullptr, err);
  CHECK(gdk_texture_get_width(t_file) == 48);
  CHECK(gdk_texture_get_height(t_file) == 48);
  g_object_unref(t_file);

  gchar* file_uri = g_filename_to_uri(tmp_path.c_str(), nullptr, nullptr);
  REQUIRE(file_uri != nullptr);
  GdkTexture* t_file_uri =
      rasterize_svg_to_texture(file_uri, 24.0f, 24.0f, 1.0f, ResizeMode::Contain, &err);
  g_free(file_uri);
  REQUIRE_MESSAGE(t_file_uri != nullptr, err);
  CHECK(gdk_texture_get_width(t_file_uri) == 24);
  CHECK(gdk_texture_get_height(t_file_uri) == 24);
  g_object_unref(t_file_uri);
  std::error_code ec;
  std::filesystem::remove(tmp_path, ec);

  // Invalid SVG fails cleanly with error message
  err.clear();
  GdkTexture* t_bad =
      rasterize_svg_to_texture("<svg><unclosed", 24.0f, 24.0f, 1.0f, ResizeMode::Contain, &err);
  CHECK(t_bad == nullptr);
  CHECK_FALSE(err.empty());
}

TEST_CASE("Icon fonts: single-pass PangoTextEngine shaping and color-only recolor without layout") {
  constexpr const char* kIconFontBundle = R"js(
import { mount, signal } from "cppsh";
import { element, prop, bindProp, append, text } from "cppsh:rt";

const active = signal(false);

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 120, flexDirection: "row", gap: 8 });
  prop(root, "onPress", () => active.update((v) => !v));

  // Single-span Unicode icon glyph with custom fontFamily
  const singleIcon = element("text");
  bindProp(singleIcon, "style", () => ({
    fontFamily: "Monospace",
    fontSize: 18,
    color: active() ? "#22c55e" : "#64748b",
  }));
  append(singleIcon, text("\u2713"));
  append(root, singleIcon);

  // Multi-span inline icon glyph + label flattened in one single-pass Pango layout
  const badge = element("text");
  prop(badge, "style", { fontSize: 14, color: "#e2e8f0" });
  const glyphSpan = element("text");
  bindProp(glyphSpan, "style", () => ({
    fontFamily: "Monospace",
    fontSize: 16,
    color: active() ? "#38bdf8" : "#94a3b8",
  }));
  append(glyphSpan, text("\u2699"));
  append(badge, glyphSpan);
  append(badge, text(" Build"));
  append(root, badge);

  return root;
});
)js";

  auto pango = std::make_shared<linux_platform::PangoTextEngine>();
  HeadlessEngine engine(pango, Size{320.0f, 120.0f});
  auto init = engine.load_module(kIconFontBundle, "icon_font.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId root_id = kInvalidNodeId;
  NodeId single_id = kInvalidNodeId;
  NodeId badge_id = kInvalidNodeId;
  std::shared_ptr<const PreparedText> single_layout;
  std::shared_ptr<const PreparedText> badge_layout;

  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) root_id = m->id;
    }
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      REQUIRE(tl->layout != nullptr);
      std::string plain = tl->layout->content.plain_text();
      if (plain == "\xE2\x9C\x93") {
        single_id = tl->id;
        single_layout = tl->layout;
      } else if (plain == "\xE2\x9A\x99 Build") {
        badge_id = tl->id;
        badge_layout = tl->layout;
      }
    }
  }

  REQUIRE(root_id != kInvalidNodeId);
  REQUIRE(single_id != kInvalidNodeId);
  REQUIRE(badge_id != kInvalidNodeId);
  REQUIRE(single_layout != nullptr);
  REQUIRE(badge_layout != nullptr);

  CHECK(single_layout->has_shaped_runs);
  CHECK_FALSE(single_layout->runs.empty());
  CHECK(single_layout->content.spans.size() == 1);
  CHECK(single_layout->content.spans[0].style.font_family == "Monospace");
  CHECK(single_layout->runs[0].color == *Color::parse("#64748b"));

  CHECK(badge_layout->has_shaped_runs);
  CHECK(badge_layout->content.spans.size() == 2);
  CHECK(badge_layout->content.spans[0].style.font_family == "Monospace");
  CHECK(badge_layout->runs.size() >= 2);
  CHECK(badge_layout->runs[0].color == *Color::parse("#94a3b8"));

  // Toggle active state: MUST recolor both icon-font texts via fast path with ZERO Yoga layout!
  auto turn = engine.dispatch_press(root_id);
  REQUIRE_MESSAGE(turn.js.ok, turn.js.error);

  int frame_updates = 0;
  std::shared_ptr<const PreparedText> updated_single;
  std::shared_ptr<const PreparedText> updated_badge;
  for (const auto& item : turn.batch.items) {
    if (std::holds_alternative<MountSetFrame>(item)) ++frame_updates;
    if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
      if (tl->id == single_id) updated_single = tl->layout;
      if (tl->id == badge_id) updated_badge = tl->layout;
    }
  }
  CHECK(frame_updates == 0);
  REQUIRE(updated_single != nullptr);
  REQUIRE(updated_badge != nullptr);
  CHECK(updated_single->has_shaped_runs);
  CHECK(updated_single->runs.size() == single_layout->runs.size());
  CHECK(updated_single->runs[0].glyphs == single_layout->runs[0].glyphs);
  CHECK(updated_single->runs[0].color == *Color::parse("#22c55e"));
  CHECK(updated_badge->runs[0].color == *Color::parse("#38bdf8"));
}

TEST_CASE("Icon: svg prop, tint clearing, unmount cleanup, and dual-thread scaleFactor updates") {
  constexpr const char* kDualIconApp = R"js(
import { mount, signal, scaleFactor } from "cppsh";
import { element, prop, bindProp, append, insert, cond } from "cppsh:rt";

const showIcon = signal(true);
const tint = signal("#a855f7");

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 300, height: 200 });
  prop(root, "onPress", () => {
    if (tint() !== null) {
      tint.set(null);
    } else {
      showIcon.set(false);
    }
  });

  const scaleLabel = element("text");
  insert(scaleLabel, () => `scale:${scaleFactor()}`);
  append(root, scaleLabel);

  insert(root, cond(
    () => showIcon(),
    () => {
      const ic = element("icon");
      prop(ic, "svg", '<svg viewBox="0 0 16 16"><circle cx="8" cy="8" r="6"/></svg>');
      prop(ic, "size", 24);
      bindProp(ic, "tintColor", () => tint());
      return ic;
    }
  ));

  return root;
});
)js";

  std::mutex mu;
  std::condition_variable cv;
  std::vector<MountBatch> batches;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.initial_viewport = Size{300.0f, 200.0f};
  cfg.initial_scale_factor = 1.0f;
  cfg.on_mount = [&](MountBatch b) {
    {
      std::lock_guard lock(mu);
      batches.push_back(std::move(b));
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    {
      std::lock_guard lock(mu);
      errors.push_back(std::move(err));
    }
    cv.notify_all();
  };

  auto wait_for = [&](auto pred) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, std::chrono::seconds(3), [&]() { return pred(batches); });
  };

  {
    Engine engine(std::move(cfg));
    engine.load_module(kDualIconApp, "dual_icon.js");

    NodeId root_id = kInvalidNodeId;
    NodeId icon_id = kInvalidNodeId;
    REQUIRE(wait_for([&](const auto& bs) {
      for (const auto& b : bs) {
        for (const auto& item : b.items) {
          if (auto* m = std::get_if<MountSetEventMask>(&item)) {
            if (m->mask.has(EventMask::kPress)) root_id = m->id;
          }
          if (auto* ic = std::get_if<MountSetIconProps>(&item)) {
            if (ic->props.tint_color == Color::parse("#a855f7")) {
              icon_id = ic->id;
            }
          }
        }
      }
      return root_id != kInvalidNodeId && icon_id != kInvalidNodeId;
    }));

    // Update scaleFactor -> JS reactive signal updates cleanly
    engine.set_scale_factor(2.0f);
    REQUIRE(wait_for([](const auto& bs) {
      for (const auto& b : bs) {
        for (const auto& item : b.items) {
          if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
            if (tl->layout && tl->layout->content.plain_text() == "scale:2") return true;
          }
        }
      }
      return false;
    }));

    // Press 1: clears tintColor to nullopt
    engine.dispatch_press(root_id);
    REQUIRE(wait_for([&](const auto& bs) {
      for (const auto& b : bs) {
        for (const auto& item : b.items) {
          if (auto* ic = std::get_if<MountSetIconProps>(&item)) {
            if (ic->id == icon_id && !ic->props.tint_color.has_value()) return true;
          }
        }
      }
      return false;
    }));

    // Press 2: unmounts <Icon> -> emits MountDestroyView cleanly
    engine.dispatch_press(root_id);
    REQUIRE(wait_for([&](const auto& bs) {
      for (const auto& b : bs) {
        for (const auto& item : b.items) {
          if (auto* dst = std::get_if<MountDestroyView>(&item)) {
            if (dst->id == icon_id) return true;
          }
        }
      }
      return false;
    }));
  }

  CHECK(errors.empty());
}
