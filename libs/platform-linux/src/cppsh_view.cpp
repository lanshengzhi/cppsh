#include "cppsh/core/transition.hpp"
#include "cppsh/engine/bundle.hpp"
#include "cppsh/platform/linux/cppsh_view.hpp"
#include "cppsh/platform/linux/linux_desktop_services.hpp"
#include "cppsh/platform/linux/pango_text.hpp"
#include "cppsh/platform/linux/svg_raster.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

struct CppshViewData {
  cppsh::NodeId node_id = cppsh::kInvalidNodeId;
  cppsh::ViewKind kind = cppsh::ViewKind::View;
  std::shared_ptr<cppsh::linux_platform::SurfaceRenderCache> render_cache;
  cppsh::Bounds frame;
  bool has_frame = false;
  cppsh::LayoutAnimationConfig layout_animation;
  std::unique_ptr<cppsh::FrameTransitionState> frame_transition;
  guint frame_tick_id = 0;
  cppsh::ViewStyle style;
  bool has_style = false;
  std::unique_ptr<cppsh::StyleTransitionState> style_transition;
  guint transition_tick_id = 0;
  cppsh::AnimTransform anim_transform;
  cppsh::EventMask event_mask;
  cppsh::linux_platform::ViewEventCallbacks callbacks;

  // Text (pre-shaped GskRenderNodes OR fallback PangoLayout)
  std::shared_ptr<const cppsh::PreparedText> prepared_text;
  std::vector<GskRenderNode*> cached_text_bg_nodes;
  std::vector<GskRenderNode*> cached_text_nodes;
  bool text_nodes_built = false;
  PangoLayout* cached_layout = nullptr;
  bool text_selectable = false;
  std::vector<cppsh::Bounds> selection_rects;
  cppsh::Color selection_color = cppsh::Color::transparent();

  // Scroll
  cppsh::ScrollConfig scroll_config;
  cppsh::Size scroll_content_size;
  cppsh::Point scroll_offset;
  // Smooth scroll animation (GdkFrameClock) & draggable overlay scrollbar state
  bool scroll_anim_active = false;
  cppsh::Point scroll_anim_start;
  cppsh::Point scroll_anim_target;
  gint64 scroll_anim_start_us = 0;
  gint64 scroll_anim_duration_us = 150000;
  guint scroll_tick_id = 0;
  bool scrollbar_hovered = false;
  bool scrollbar_dragging = false;
  bool scrollbar_recent = false;
  guint scrollbar_fade_id = 0;
  float scrollbar_drag_start_offset = 0.0f;

  // Custom-drawn Input (Pango + GSK + GtkIMMulticontext; zero GtkText child!)
  cppsh::InputProps input_props;
  cppsh::InputRenderState input_state;
  bool has_input_state = false;
  GtkIMContext* im_context = nullptr;
  std::string im_preedit;
  bool im_in_key_press = false;
  std::string im_committed_in_key;
  guint caret_blink_id = 0;
  bool caret_visible = true;
  cppsh::linux_platform::InputEventCallbacks input_callbacks;
  cppsh::linux_platform::ClickTracker click_tracker;

  // Image & Icon (async GTask raster/SVG decoding + shared HiDPI texture cache)
  cppsh::ImageProps image_props;
  cppsh::IconProps icon_props;
  std::string loaded_image_source;
  std::string loaded_texture_key;
  uint64_t image_load_gen = 0;
  GdkTexture* texture = nullptr;
  float texture_scale = 1.0f;
  float scale_factor = 1.0f;
  bool has_explicit_scale = false;

  // Overlay
  cppsh::OverlayProps overlay_props;

  // Native hosted GTK widget
  GtkWidget* native_widget = nullptr;
  std::function<void(const std::unordered_map<std::string, cppsh::NativeValue>&)> on_native_props;

  // Native delayed tooltip (500ms default + 300ms warm grace period)
  std::optional<cppsh::TooltipConfig> tooltip;
  guint tooltip_timer_id = 0;
  GtkWidget* tooltip_popover = nullptr;

  // Gestures & Controllers & Resize
  GtkGesture* click_gesture = nullptr;
  GtkGesture* active_gesture = nullptr;
  bool active_pressed = false;
  GtkGesture* context_menu_gesture = nullptr;
  GtkEventController* pointer_ctrl = nullptr;
  GtkEventController* motion_ctrl = nullptr;
  GtkEventController* focus_ctrl = nullptr;
  GtkDropTarget* drop_target = nullptr;
  bool has_direct_focus = false;
  std::function<void(cppsh::NodeId)> surface_on_focus;
  std::function<void(cppsh::NodeId)> surface_on_blur;
  std::optional<std::string> cursor_override;
  std::function<void(cppsh::Size)> on_resize;
  int last_alloc_w = -1;
  int last_alloc_h = -1;
};

void init_rounded_rect(GskRoundedRect* rr,
                       const graphene_rect_t* rect,
                       const cppsh::BorderRadii& radii) noexcept {
  graphene_size_t tl{radii.top_left, radii.top_left};
  graphene_size_t tr{radii.top_right, radii.top_right};
  graphene_size_t br{radii.bottom_right, radii.bottom_right};
  graphene_size_t bl{radii.bottom_left, radii.bottom_left};
  gsk_rounded_rect_init(rr, rect, &tl, &tr, &br, &bl);
}

void clear_cached_text(CppshViewData* d) {
  for (GskRenderNode* node : d->cached_text_bg_nodes) {
    gsk_render_node_unref(node);
  }
  d->cached_text_bg_nodes.clear();
  for (GskRenderNode* node : d->cached_text_nodes) {
    gsk_render_node_unref(node);
  }
  d->cached_text_nodes.clear();
  d->text_nodes_built = false;
  if (d->cached_layout) {
    g_object_unref(d->cached_layout);
    d->cached_layout = nullptr;
  }
}

}  // namespace

struct _CppshView {
  GtkWidget parent_instance;
  CppshViewData* data;
};

G_DEFINE_TYPE(CppshView, cppsh_view, GTK_TYPE_WIDGET)

static void cppsh_view_refresh_media(CppshView* self, bool source_changed);

static void cppsh_view_build_text_nodes(CppshView* self) {
  auto* d = self->data;
  if (!d) return;
  clear_cached_text(d);

  std::shared_ptr<const cppsh::PreparedText> prepared;
  if (d->kind == cppsh::ViewKind::Text) {
    prepared = d->prepared_text;
  } else if (d->kind == cppsh::ViewKind::Input && d->has_input_state) {
    prepared = d->input_state.text_layout;
  }

  if (!prepared || prepared->content.empty()) {
    d->text_nodes_built = true;
    return;
  }

  PangoContext* pctx = (d->render_cache && d->render_cache->font_context)
                           ? d->render_cache->font_context
                           : gtk_widget_get_pango_context(GTK_WIDGET(self));
  if (!pctx) return;

  if (prepared->has_shaped_runs) {
    // ZERO Pango shaping on main thread! Construct GskRenderNodes directly from engine GlyphRuns:
    // 1. Inline background highlight rects (behind glyphs)
    // 2. GskTextNodes for glyph runs
    // 3. Underline / strikethrough decoration rects
    const auto& runs = prepared->runs;
    d->cached_text_nodes.reserve(runs.size() * 2);

    for (const auto& run : runs) {
      if (!run.background_color.is_transparent() && run.width > 0.0f && run.line_height > 0.0f) {
        GdkRGBA bg{run.background_color.r, run.background_color.g, run.background_color.b,
                   run.background_color.a};
        graphene_rect_t bg_rect{{run.x - run.bg_padding_x, run.line_y},
                                {run.width + 2.0f * run.bg_padding_x, run.line_height}};
        if (GskRenderNode* bg_node = gsk_color_node_new(&bg, &bg_rect)) {
          if (run.bg_radius > 0.0f) {
            GskRoundedRect rr;
            gsk_rounded_rect_init_from_rect(&rr, &bg_rect, run.bg_radius);
            GskRenderNode* rounded = gsk_rounded_clip_node_new(bg_node, &rr);
            gsk_render_node_unref(bg_node);
            bg_node = rounded;
          }
          if (bg_node) d->cached_text_bg_nodes.push_back(bg_node);
        }
      }
    }

    for (const auto& run : runs) {
      if (!run.has_visible_glyphs || run.glyphs.empty()) continue;
      PangoFont* font = d->render_cache ? d->render_cache->get_font(pctx, run.font_desc) : nullptr;
      if (!font) continue;

      PangoGlyphString* gs = pango_glyph_string_new();
      pango_glyph_string_set_size(gs, static_cast<int>(run.glyphs.size()));
      for (size_t i = 0; i < run.glyphs.size(); ++i) {
        const auto& gi = run.glyphs[i];
        gs->glyphs[i].glyph = gi.glyph;
        gs->glyphs[i].geometry.width = gi.width;
        gs->glyphs[i].geometry.x_offset = gi.x_offset;
        gs->glyphs[i].geometry.y_offset = gi.y_offset;
        gs->glyphs[i].attr.is_cluster_start = gi.is_cluster_start ? 1 : 0;
        gs->glyphs[i].attr.is_color = gi.is_color ? 1 : 0;
        gs->log_clusters[i] = static_cast<int>(i);
      }

      GdkRGBA rgba{run.color.r, run.color.g, run.color.b, run.color.a};
      graphene_point_t origin{run.x, run.y};
      GskRenderNode* node = gsk_text_node_new(font, gs, &rgba, &origin);
      pango_glyph_string_free(gs);
      if (node) {
        d->cached_text_nodes.push_back(node);
      }
    }

    for (const auto& run : runs) {
      if (run.decoration == cppsh::TextDecorationLine::None || run.width <= 0.0f) continue;
      GdkRGBA fg{run.color.r, run.color.g, run.color.b, run.color.a};
      if (run.decoration == cppsh::TextDecorationLine::Underline ||
          run.decoration == cppsh::TextDecorationLine::UnderlineLineThrough) {
        graphene_rect_t ul_rect{{run.x, run.underline_y}, {run.width, run.underline_thickness}};
        if (GskRenderNode* ul_node = gsk_color_node_new(&fg, &ul_rect)) {
          d->cached_text_nodes.push_back(ul_node);
        }
      }
      if (run.decoration == cppsh::TextDecorationLine::LineThrough ||
          run.decoration == cppsh::TextDecorationLine::UnderlineLineThrough) {
        graphene_rect_t st_rect{{run.x, run.strikethrough_y},
                                {run.width, run.strikethrough_thickness}};
        if (GskRenderNode* st_node = gsk_color_node_new(&fg, &st_rect)) {
          d->cached_text_nodes.push_back(st_node);
        }
      }
    }

    d->text_nodes_built = true;
    return;
  }

  // Fallback path (only when running with non-shaping TextEngine such as FallbackTextEngine)
  d->cached_layout = pango_layout_new(pctx);
  float wrap_w = (prepared->wrap_width > 0.0f) ? prepared->wrap_width
                 : (d->kind == cppsh::ViewKind::Text && d->frame.width > 0.0f ? d->frame.width : 0.0f);
  cppsh::linux_platform::configure_pango_layout(d->cached_layout, prepared->content, wrap_w, true);
  d->text_nodes_built = true;
}

static void cppsh_view_clamp_scroll(CppshView* self, float view_w, float view_h) {
  auto* d = self->data;
  if (!d || d->kind != cppsh::ViewKind::Scroll) return;
  float max_x = std::max(0.0f, d->scroll_content_size.width - view_w);
  float max_y = std::max(0.0f, d->scroll_content_size.height - view_h);
  d->scroll_offset.x = std::clamp(d->scroll_offset.x, 0.0f, max_x);
  d->scroll_offset.y = std::clamp(d->scroll_offset.y, 0.0f, max_y);
}

static void cppsh_view_measure(GtkWidget* /*widget*/,
                               GtkOrientation /*orientation*/,
                               int /*for_size*/,
                               int* minimum,
                               int* natural,
                               int* minimum_baseline,
                               int* natural_baseline) {
  *minimum = 0;
  *natural = 0;
  *minimum_baseline = -1;
  *natural_baseline = -1;
}

static void cppsh_view_size_allocate(GtkWidget* widget, int width, int height, int /*baseline*/) {
  auto* self = CPPSH_VIEW(widget);
  auto* d = self->data;
  if (!d) return;

  if (d->on_resize && (width != d->last_alloc_w || height != d->last_alloc_h) && width > 0 &&
      height > 0) {
    d->last_alloc_w = width;
    d->last_alloc_h = height;
    d->on_resize(cppsh::Size{static_cast<float>(width), static_cast<float>(height)});
  }

  if (d->kind == cppsh::ViewKind::Input) {
    return;
  }

  if (d->kind == cppsh::ViewKind::Native && d->native_widget) {
    gtk_widget_allocate(d->native_widget, std::max(0, width), std::max(0, height), -1, nullptr);
    return;
  }

  float sx = 0.0f;
  float sy = 0.0f;
  if (d->kind == cppsh::ViewKind::Scroll) {
    bool vp_changed =
        (width != d->last_alloc_w || height != d->last_alloc_h) && width > 0 && height > 0;
    d->last_alloc_w = width;
    d->last_alloc_h = height;
    cppsh_view_clamp_scroll(self, static_cast<float>(width), static_cast<float>(height));
    sx = d->scroll_offset.x;
    sy = d->scroll_offset.y;
    if (vp_changed && d->event_mask.has(cppsh::EventMask::kScroll) && d->callbacks.on_scroll) {
      d->callbacks.on_scroll(
          d->node_id,
          cppsh::ScrollMetrics{sx, sy, static_cast<float>(width), static_cast<float>(height)});
    }
  }

  if (d->kind == cppsh::ViewKind::Image || d->kind == cppsh::ViewKind::Icon) {
    bool alloc_changed =
        (width != d->last_alloc_w || height != d->last_alloc_h) && width > 0 && height > 0;
    d->last_alloc_w = width;
    d->last_alloc_h = height;
    if (alloc_changed && !d->loaded_image_source.empty() &&
        cppsh::linux_platform::is_svg_source(d->loaded_image_source)) {
      cppsh_view_refresh_media(self, /*source_changed=*/false);
    }
  }

  if (d->tooltip_popover && gtk_widget_get_visible(d->tooltip_popover)) {
    gtk_popover_present(GTK_POPOVER(d->tooltip_popover));
  }

  for (GtkWidget* child = gtk_widget_get_first_child(widget); child != nullptr;
       child = gtk_widget_get_next_sibling(child)) {
    if (!CPPSH_IS_VIEW(child)) continue;
    auto* cv = CPPSH_VIEW(child);
    if (!cv->data) continue;
    const auto& f = cv->data->frame;
    int cw = std::max(0, static_cast<int>(std::lround(f.width)));
    int ch = std::max(0, static_cast<int>(std::lround(f.height)));
    graphene_point_t pt{f.x - sx, f.y - sy};
    GskTransform* transform = gsk_transform_translate(nullptr, &pt);
    gtk_widget_allocate(child, cw, ch, -1, transform);
  }
}

static void cppsh_view_snapshot(GtkWidget* widget, GtkSnapshot* snapshot) {
  auto* self = CPPSH_VIEW(widget);
  auto* d = self->data;
  if (!d) return;

  float w = static_cast<float>(gtk_widget_get_width(widget));
  float h = static_cast<float>(gtk_widget_get_height(widget));
  const auto& s = d->style;
  const auto& at = d->anim_transform;

  float effective_opacity = at.opacity.value_or(s.opacity);
  bool pushed_opacity = false;
  if (effective_opacity < 0.999f) {
    gtk_snapshot_push_opacity(snapshot, std::clamp(effective_opacity, 0.0f, 1.0f));
    pushed_opacity = true;
  }

  bool has_transform = (std::fabs(at.translate_x) > 0.001f || std::fabs(at.translate_y) > 0.001f ||
                        std::fabs(at.scale - 1.0f) > 0.0005f || std::fabs(at.rotation_deg) > 0.001f);
  if (has_transform) {
    gtk_snapshot_save(snapshot);
    graphene_point_t center{w * 0.5f + at.translate_x, h * 0.5f + at.translate_y};
    gtk_snapshot_translate(snapshot, &center);
    if (std::fabs(at.rotation_deg) > 0.001f) {
      gtk_snapshot_rotate(snapshot, at.rotation_deg);
    }
    if (std::fabs(at.scale - 1.0f) > 0.0005f) {
      gtk_snapshot_scale(snapshot, at.scale, at.scale);
    }
    graphene_point_t neg_center{-w * 0.5f, -h * 0.5f};
    gtk_snapshot_translate(snapshot, &neg_center);
  }

  graphene_rect_t rect{{0.0f, 0.0f}, {w, h}};

  // Outset box shadow (drawn behind background)
  if (s.box_shadow.has_value() && !s.box_shadow->inset && !s.box_shadow->color.is_transparent() &&
      w > 0.0f && h > 0.0f) {
    const auto& bs = *s.box_shadow;
    GskRoundedRect rr;
    init_rounded_rect(&rr, &rect, s.border_radii);
    GdkRGBA sc{bs.color.r, bs.color.g, bs.color.b, bs.color.a};
    gtk_snapshot_append_outset_shadow(
        snapshot, &rr, &sc, bs.offset_x, bs.offset_y, bs.spread_radius, bs.blur_radius);
  }

  // Overlay modal backdrop
  if (d->kind == cppsh::ViewKind::Overlay && d->overlay_props.modal &&
      !d->overlay_props.backdrop_color.is_transparent() && w > 0.0f && h > 0.0f) {
    const auto& bc = d->overlay_props.backdrop_color;
    GdkRGBA rgba{bc.r, bc.g, bc.b, bc.a};
    gtk_snapshot_append_color(snapshot, &rgba, &rect);
  }

  if (!s.background_color.is_transparent() && w > 0.0f && h > 0.0f) {
    GdkRGBA bg{s.background_color.r, s.background_color.g, s.background_color.b,
               s.background_color.a};
    if (s.border_radii.any()) {
      GskRoundedRect rr;
      init_rounded_rect(&rr, &rect, s.border_radii);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      gtk_snapshot_append_color(snapshot, &bg, &rect);
      gtk_snapshot_pop(snapshot);
    } else {
      gtk_snapshot_append_color(snapshot, &bg, &rect);
    }
  }

  // Linear gradient background (`backgroundImage: linear-gradient(...)`) via GskLinearGradientNode
  if (const auto* grad = s.background_gradient(); grad && grad->stops.size() >= 2 && w > 0.0f &&
      h > 0.0f) {
    const auto& g = *grad;
    const float rad = g.angle_deg * (std::numbers::pi_v<float> / 180.0f);
    const float dx = std::sin(rad);
    const float dy = -std::cos(rad);
    const float half_len = 0.5f * (std::fabs(w * dx) + std::fabs(h * dy));
    const float cx = w * 0.5f;
    const float cy = h * 0.5f;
    graphene_point_t start_pt{cx - dx * half_len, cy - dy * half_len};
    graphene_point_t end_pt{cx + dx * half_len, cy + dy * half_len};

    std::vector<GskColorStop> stops;
    stops.reserve(g.stops.size());
    for (const auto& st : g.stops) {
      stops.push_back(GskColorStop{
          std::clamp(st.offset, 0.0f, 1.0f),
          GdkRGBA{st.color.r, st.color.g, st.color.b, st.color.a},
      });
    }
    if (s.border_radii.any()) {
      GskRoundedRect rr;
      init_rounded_rect(&rr, &rect, s.border_radii);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      gtk_snapshot_append_linear_gradient(
          snapshot, &rect, &start_pt, &end_pt, stops.data(), stops.size());
      gtk_snapshot_pop(snapshot);
    } else {
      gtk_snapshot_append_linear_gradient(
          snapshot, &rect, &start_pt, &end_pt, stops.data(), stops.size());
    }
  }

  // Inset box shadow (drawn inside background)
  if (s.box_shadow.has_value() && s.box_shadow->inset && !s.box_shadow->color.is_transparent() &&
      w > 0.0f && h > 0.0f) {
    const auto& bs = *s.box_shadow;
    GskRoundedRect rr;
    init_rounded_rect(&rr, &rect, s.border_radii);
    GdkRGBA sc{bs.color.r, bs.color.g, bs.color.b, bs.color.a};
    gtk_snapshot_append_inset_shadow(
        snapshot, &rr, &sc, bs.offset_x, bs.offset_y, bs.spread_radius, bs.blur_radius);
  }

  if ((d->kind == cppsh::ViewKind::Image || d->kind == cppsh::ViewKind::Icon) && d->texture &&
      w > 0.0f && h > 0.0f) {
    float tex_scale = (d->texture_scale > 0.0f) ? d->texture_scale : 1.0f;
    float tw = static_cast<float>(gdk_texture_get_width(d->texture)) / tex_scale;
    float th = static_cast<float>(gdk_texture_get_height(d->texture)) / tex_scale;
    cppsh::ResizeMode rmode = (d->kind == cppsh::ViewKind::Icon) ? d->icon_props.resize_mode
                                                                 : d->image_props.resize_mode;
    const std::optional<cppsh::Color>& tint =
        (d->kind == cppsh::ViewKind::Icon) ? d->icon_props.tint_color : d->image_props.tint_color;
    graphene_rect_t dest = rect;
    if (tw > 0.0f && th > 0.0f) {
      switch (rmode) {
        case cppsh::ResizeMode::Stretch:
          break;
        case cppsh::ResizeMode::Contain: {
          float scale = std::min(w / tw, h / th);
          float dw = tw * scale;
          float dh = th * scale;
          dest = graphene_rect_t{{(w - dw) * 0.5f, (h - dh) * 0.5f}, {dw, dh}};
          break;
        }
        case cppsh::ResizeMode::Cover: {
          float scale = std::max(w / tw, h / th);
          float dw = tw * scale;
          float dh = th * scale;
          dest = graphene_rect_t{{(w - dw) * 0.5f, (h - dh) * 0.5f}, {dw, dh}};
          break;
        }
        case cppsh::ResizeMode::Center: {
          dest = graphene_rect_t{{(w - tw) * 0.5f, (h - th) * 0.5f}, {tw, th}};
          break;
        }
      }
    }

    auto draw_media = [&]() {
      if (!tint.has_value()) {
        gtk_snapshot_append_texture(snapshot, d->texture, &dest);
      } else if (!tint->is_transparent()) {
        GdkRGBA tint_rgba{tint->r, tint->g, tint->b, tint->a};
        GskRenderNode* src_node = gsk_color_node_new(&tint_rgba, &dest);
        GskRenderNode* mask_node = gsk_texture_node_new(d->texture, &dest);
        GskRenderNode* masked = gsk_mask_node_new(src_node, mask_node, GSK_MASK_MODE_ALPHA);
        gtk_snapshot_append_node(snapshot, masked);
        gsk_render_node_unref(masked);
        gsk_render_node_unref(mask_node);
        gsk_render_node_unref(src_node);
      }
    };

    if (s.border_radii.any()) {
      GskRoundedRect rr;
      init_rounded_rect(&rr, &rect, s.border_radii);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      draw_media();
      gtk_snapshot_pop(snapshot);
    } else {
      gtk_snapshot_push_clip(snapshot, &rect);
      draw_media();
      gtk_snapshot_pop(snapshot);
    }
  }

  if (d->kind == cppsh::ViewKind::Text && d->prepared_text && !d->prepared_text->content.empty()) {
    if (!d->text_nodes_built) {
      cppsh_view_build_text_nodes(self);
    }
    const bool clip_text =
        (d->prepared_text->content.number_of_lines > 0 || d->prepared_text->is_truncated) &&
        w > 0.0f && h > 0.0f;
    if (clip_text) {
      gtk_snapshot_push_clip(snapshot, &rect);
    }
    for (GskRenderNode* bg_node : d->cached_text_bg_nodes) {
      gtk_snapshot_append_node(snapshot, bg_node);
    }
    if (!d->selection_rects.empty() && !d->selection_color.is_transparent()) {
      GdkRGBA sel_rgba{d->selection_color.r, d->selection_color.g, d->selection_color.b,
                       d->selection_color.a};
      for (const auto& sr : d->selection_rects) {
        if (sr.width > 0.0f && sr.height > 0.0f) {
          graphene_rect_t gr{{sr.x, sr.y}, {sr.width, sr.height}};
          gtk_snapshot_append_color(snapshot, &sel_rgba, &gr);
        }
      }
    }
    if (!d->cached_text_nodes.empty()) {
      for (GskRenderNode* node : d->cached_text_nodes) {
        gtk_snapshot_append_node(snapshot, node);
      }
    } else if (d->cached_layout) {
      GdkRGBA fg{0.0f, 0.0f, 0.0f, 1.0f};
      gtk_snapshot_append_layout(snapshot, d->cached_layout, &fg);
    }
    if (clip_text) {
      gtk_snapshot_pop(snapshot);
    }
  }

  if (d->kind == cppsh::ViewKind::Input && d->has_input_state && w > 0.0f && h > 0.0f) {
    const auto& ist = d->input_state;
    float pl = ist.padding.left.value_or(10.0f) + s.border_widths.left;
    float pr = ist.padding.right.value_or(10.0f) + s.border_widths.right;
    float pt = ist.padding.top.value_or(6.0f) + s.border_widths.top;
    float pb = ist.padding.bottom.value_or(6.0f) + s.border_widths.bottom;
    float iw = std::max(0.0f, w - pl - pr);
    float ih = std::max(0.0f, h - pt - pb);

    if (iw > 0.0f && ih > 0.0f) {
      graphene_rect_t inner_rect{{pl, pt}, {iw, ih}};
      gtk_snapshot_push_clip(snapshot, &inner_rect);
      gtk_snapshot_save(snapshot);
      graphene_point_t origin{pl - ist.scroll_offset.x, pt - ist.scroll_offset.y};
      gtk_snapshot_translate(snapshot, &origin);

      // 1. Selection highlight rects behind text
      if (!ist.selection_rects.empty()) {
        float sel_alpha = ist.focused ? ist.selection_color.a : (ist.selection_color.a * 0.5f);
        GdkRGBA sel_rgba{ist.selection_color.r, ist.selection_color.g, ist.selection_color.b,
                         sel_alpha};
        for (const auto& sr : ist.selection_rects) {
          if (sr.width > 0.0f && sr.height > 0.0f) {
            graphene_rect_t r{{sr.x, sr.y}, {sr.width, sr.height}};
            gtk_snapshot_append_color(snapshot, &sel_rgba, &r);
          }
        }
      }

      // 2. Shaped text / placeholder / underlined IME preedit
      if (ist.text_layout && !ist.text_layout->content.empty()) {
        if (!d->text_nodes_built) {
          cppsh_view_build_text_nodes(self);
        }
        for (GskRenderNode* bg_node : d->cached_text_bg_nodes) {
          gtk_snapshot_append_node(snapshot, bg_node);
        }
        if (!d->cached_text_nodes.empty()) {
          for (GskRenderNode* node : d->cached_text_nodes) {
            gtk_snapshot_append_node(snapshot, node);
          }
        } else if (d->cached_layout) {
          GdkRGBA fg{0.0f, 0.0f, 0.0f, 1.0f};
          gtk_snapshot_append_layout(snapshot, d->cached_layout, &fg);
        }
      }

      // 3. Caret bar
      if (ist.focused && ist.editable && d->caret_visible) {
        const auto& cr = ist.caret_rect;
        graphene_rect_t caret_r{{cr.x, cr.y},
                                {std::max(1.5f, cr.width), std::max(1.0f, cr.height)}};
        GdkRGBA cc{ist.caret_color.r, ist.caret_color.g, ist.caret_color.b, ist.caret_color.a};
        gtk_snapshot_append_color(snapshot, &cc, &caret_r);
      }

      gtk_snapshot_restore(snapshot);
      gtk_snapshot_pop(snapshot);

      // 4. Subtle vertical scrollbar thumb when multiline content overflows inner height
      if (ist.multiline && ist.content_size.height > ih + 1.0f) {
        float ch = ist.content_size.height;
        float thumb_h = std::max(20.0f, (ih / ch) * ih);
        float track = std::max(1.0f, ih - thumb_h);
        float ratio = std::clamp(ist.scroll_offset.y / std::max(1.0f, ch - ih), 0.0f, 1.0f);
        graphene_rect_t bar{{w - s.border_widths.right - 6.0f, pt + ratio * track + 1.0f},
                            {4.0f, std::max(4.0f, thumb_h - 2.0f)}};
        GskRoundedRect rr;
        gsk_rounded_rect_init_from_rect(&rr, &bar, 2.0f);
        GdkRGBA bar_color{0.15f, 0.18f, 0.22f, 0.30f};
        gtk_snapshot_push_rounded_clip(snapshot, &rr);
        gtk_snapshot_append_color(snapshot, &bar_color, &bar);
        gtk_snapshot_pop(snapshot);
      }
    }
  }

  // Overflow clipping for children (supports per-corner border radii!)
  bool pushed_clip = false;
  if ((s.overflow == cppsh::Overflow::Hidden || d->kind == cppsh::ViewKind::Scroll) && w > 0.0f &&
      h > 0.0f) {
    if (s.border_radii.any()) {
      GskRoundedRect rr;
      init_rounded_rect(&rr, &rect, s.border_radii);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
    } else {
      gtk_snapshot_push_clip(snapshot, &rect);
    }
    pushed_clip = true;
  }

  for (GtkWidget* child = gtk_widget_get_first_child(widget); child != nullptr;
       child = gtk_widget_get_next_sibling(child)) {
    gtk_widget_snapshot_child(widget, child, snapshot);
  }

  if (pushed_clip) {
    gtk_snapshot_pop(snapshot);
  }

  const bool has_visible_border =
      (s.border_widths.top > 0.0f && !s.border_colors.top.is_transparent()) ||
      (s.border_widths.right > 0.0f && !s.border_colors.right.is_transparent()) ||
      (s.border_widths.bottom > 0.0f && !s.border_colors.bottom.is_transparent()) ||
      (s.border_widths.left > 0.0f && !s.border_colors.left.is_transparent());
  if (has_visible_border && w > 0.0f && h > 0.0f) {
    GskRoundedRect rr;
    init_rounded_rect(&rr, &rect, s.border_radii);
    float widths[4] = {
        s.border_widths.top,
        s.border_widths.right,
        s.border_widths.bottom,
        s.border_widths.left,
    };
    auto to_rgba = [](const cppsh::Color& c) -> GdkRGBA { return GdkRGBA{c.r, c.g, c.b, c.a}; };
    GdkRGBA colors[4] = {
        to_rgba(s.border_colors.top),
        to_rgba(s.border_colors.right),
        to_rgba(s.border_colors.bottom),
        to_rgba(s.border_colors.left),
    };
    gtk_snapshot_append_border(snapshot, &rr, widths, colors);
  }

  // Zero-layout outer focus ring (`outlineWidth` / `outlineColor` / `outlineOffset`)
  if (const auto& ol = s.outline(); ol.visible() && w > 0.0f && h > 0.0f) {
    const float outset = ol.offset + ol.width;
    graphene_rect_t orect{{-outset, -outset}, {w + 2.0f * outset, h + 2.0f * outset}};
    if (orect.size.width > 0.0f && orect.size.height > 0.0f) {
      auto expand_r = [outset](float r) -> float {
        return r > 0.0f ? std::max(0.0f, r + outset) : 0.0f;
      };
      cppsh::BorderRadii oradii{
          expand_r(s.border_radii.top_left),
          expand_r(s.border_radii.top_right),
          expand_r(s.border_radii.bottom_right),
          expand_r(s.border_radii.bottom_left),
      };
      GskRoundedRect orr;
      init_rounded_rect(&orr, &orect, oradii);
      float ow = ol.width;
      float owidths[4] = {ow, ow, ow, ow};
      GdkRGBA oc{ol.color.r, ol.color.g, ol.color.b, ol.color.a};
      GdkRGBA ocolors[4] = {oc, oc, oc, oc};
      gtk_snapshot_append_border(snapshot, &orr, owidths, ocolors);
    }
  }

  if (d->kind == cppsh::ViewKind::Scroll && d->scroll_config.shows_indicator && w > 0.0f &&
      h > 0.0f) {
    const float alpha = d->scrollbar_dragging  ? 0.76f
                        : d->scrollbar_hovered ? 0.56f
                        : d->scrollbar_recent  ? 0.42f
                                               : 0.16f;
    const float thickness = (d->scrollbar_hovered || d->scrollbar_dragging) ? 7.0f : 5.0f;
    const float radius = thickness * 0.5f;
    GdkRGBA bar_color{0.545f, 0.580f, 0.620f, alpha};

    if (!d->scroll_config.horizontal && d->scroll_content_size.height > h + 1.0f) {
      float ch = d->scroll_content_size.height;
      float thumb_h = std::max(28.0f, (h / ch) * h);
      float track = std::max(1.0f, h - thumb_h);
      float ratio = std::clamp(d->scroll_offset.y / std::max(1.0f, ch - h), 0.0f, 1.0f);
      graphene_rect_t bar{
          {w - thickness - 2.0f, ratio * track + 2.0f},
          {thickness, std::max(8.0f, thumb_h - 4.0f)},
      };
      GskRoundedRect rr;
      gsk_rounded_rect_init_from_rect(&rr, &bar, radius);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      gtk_snapshot_append_color(snapshot, &bar_color, &bar);
      gtk_snapshot_pop(snapshot);
    } else if (d->scroll_config.horizontal && d->scroll_content_size.width > w + 1.0f) {
      float cw = d->scroll_content_size.width;
      float thumb_w = std::max(28.0f, (w / cw) * w);
      float track = std::max(1.0f, w - thumb_w);
      float ratio = std::clamp(d->scroll_offset.x / std::max(1.0f, cw - w), 0.0f, 1.0f);
      graphene_rect_t bar{
          {ratio * track + 2.0f, h - thickness - 2.0f},
          {std::max(8.0f, thumb_w - 4.0f), thickness},
      };
      GskRoundedRect rr;
      gsk_rounded_rect_init_from_rect(&rr, &bar, radius);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      gtk_snapshot_append_color(snapshot, &bar_color, &bar);
      gtk_snapshot_pop(snapshot);
    }
  }

  if (has_transform) {
    gtk_snapshot_restore(snapshot);
  }

  if (pushed_opacity) {
    gtk_snapshot_pop(snapshot);
  }
}

static void hide_tooltip(CppshView* self, bool record_warm);
static void schedule_tooltip(CppshView* self);

static void cppsh_view_dispose(GObject* object) {
  auto* self = CPPSH_VIEW(object);
  if (self->data) {
    hide_tooltip(self, /*record_warm=*/false);
    if (self->data->frame_tick_id != 0) {
      gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->data->frame_tick_id);
      self->data->frame_tick_id = 0;
    }
    if (self->data->transition_tick_id != 0) {
      gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->data->transition_tick_id);
      self->data->transition_tick_id = 0;
    }
    if (self->data->scroll_tick_id != 0) {
      gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->data->scroll_tick_id);
      self->data->scroll_tick_id = 0;
      self->data->scroll_anim_active = false;
    }
    if (self->data->scrollbar_fade_id != 0) {
      g_source_remove(self->data->scrollbar_fade_id);
      self->data->scrollbar_fade_id = 0;
    }
    if (self->data->caret_blink_id != 0) {
      g_source_remove(self->data->caret_blink_id);
      self->data->caret_blink_id = 0;
    }
    if (self->data->im_context) {
      g_signal_handlers_disconnect_by_data(self->data->im_context, self);
      gtk_im_context_set_client_widget(self->data->im_context, nullptr);
      g_object_unref(self->data->im_context);
      self->data->im_context = nullptr;
    }
    self->data->native_widget = nullptr;
  }
  GtkWidget* widget = GTK_WIDGET(object);
  while (GtkWidget* child = gtk_widget_get_first_child(widget)) {
    gtk_widget_unparent(child);
  }
  G_OBJECT_CLASS(cppsh_view_parent_class)->dispose(object);
}

static void cppsh_view_finalize(GObject* object) {
  auto* self = CPPSH_VIEW(object);
  if (self->data) {
    clear_cached_text(self->data);
    if (self->data->texture) {
      g_object_unref(self->data->texture);
      self->data->texture = nullptr;
    }
    delete self->data;
    self->data = nullptr;
  }
  G_OBJECT_CLASS(cppsh_view_parent_class)->finalize(object);
}

static void cppsh_view_class_init(CppshViewClass* klass) {
  GObjectClass* obj_class = G_OBJECT_CLASS(klass);
  obj_class->dispose = cppsh_view_dispose;
  obj_class->finalize = cppsh_view_finalize;

  GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
  widget_class->measure = cppsh_view_measure;
  widget_class->size_allocate = cppsh_view_size_allocate;
  widget_class->snapshot = cppsh_view_snapshot;
}

static void cppsh_view_init(CppshView* self) {
  self->data = new CppshViewData();
  gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_VISIBLE);
}

static GtkWidget* find_surface_root_view(GtkWidget* widget) {
  GtkWidget* top = widget;
  for (GtkWidget* cur = gtk_widget_get_parent(widget); cur != nullptr;
       cur = gtk_widget_get_parent(cur)) {
    if (CPPSH_IS_VIEW(cur)) {
      top = cur;
    }
  }
  return top;
}

static uint32_t gdk_modifiers_to_buttons(GdkModifierType state) noexcept {
  uint32_t mask = 0;
  if (state & GDK_BUTTON1_MASK) mask |= 1u;
  if (state & GDK_BUTTON3_MASK) mask |= 2u;
  if (state & GDK_BUTTON2_MASK) mask |= 4u;
  return mask;
}

static int32_t gdk_button_to_w3c(guint gdk_btn, uint32_t& out_bit) noexcept {
  switch (gdk_btn) {
    case GDK_BUTTON_PRIMARY:
      out_bit = 1u;
      return 0;
    case GDK_BUTTON_MIDDLE:
      out_bit = 4u;
      return 1;
    case GDK_BUTTON_SECONDARY:
      out_bit = 2u;
      return 2;
    default:
      out_bit = 0u;
      return static_cast<int32_t>(gdk_btn);
  }
}

static void cppsh_view_sync_cursor(CppshView* self) {
  if (!self || !self->data) return;
  const char* name = cppsh::linux_platform::cppsh_view_get_effective_cursor_name(self);
  if (name) {
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self), name);
  } else {
    gtk_widget_set_cursor(GTK_WIDGET(self), nullptr);
  }
}

static void on_context_menu_pressed(GtkGestureClick* gesture,
                                    int /*n_press*/,
                                    double x,
                                    double y,
                                    gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data || !self->data->event_mask.has(cppsh::EventMask::kContextMenu) ||
      !self->data->callbacks.on_context_menu) {
    return;
  }
  int w = gtk_widget_get_width(GTK_WIDGET(self));
  int h = gtk_widget_get_height(GTK_WIDGET(self));
  if (x < 0.0 || y < 0.0 || x > static_cast<double>(w) || y > static_cast<double>(h)) {
    return;
  }

  graphene_point_t local_pt{static_cast<float>(x), static_cast<float>(y)};
  graphene_point_t vp_pt = local_pt;
  GtkWidget* root = find_surface_root_view(GTK_WIDGET(self));
  if (root && root != GTK_WIDGET(self)) {
    (void)gtk_widget_compute_point(GTK_WIDGET(self), root, &local_pt, &vp_pt);
  }

  GdkModifierType state =
      gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
  cppsh::ContextMenuEvent ev;
  ev.x = local_pt.x;
  ev.y = local_pt.y;
  ev.client_x = vp_pt.x;
  ev.client_y = vp_pt.y;
  ev.ctrl = (state & GDK_CONTROL_MASK) != 0;
  ev.shift = (state & GDK_SHIFT_MASK) != 0;
  ev.alt = (state & GDK_ALT_MASK) != 0;
  ev.meta = (state & GDK_SUPER_MASK) != 0;

  gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  self->data->callbacks.on_context_menu(self->data->node_id, ev);
}

static gboolean on_pointer_legacy_event(GtkEventControllerLegacy* /*ctrl*/,
                                        GdkEvent* event,
                                        gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data || !event) return FALSE;
  auto* d = self->data;

  GdkEventType type = gdk_event_get_event_type(event);
  if (type != GDK_BUTTON_PRESS && type != GDK_MOTION_NOTIFY && type != GDK_BUTTON_RELEASE) {
    return FALSE;
  }

  if (type == GDK_BUTTON_PRESS &&
      (!d->event_mask.has(cppsh::EventMask::kPointerDown) || !d->callbacks.on_pointer_down)) {
    return FALSE;
  }
  if (type == GDK_MOTION_NOTIFY &&
      (!d->event_mask.has(cppsh::EventMask::kPointerMove) || !d->callbacks.on_pointer_move)) {
    return FALSE;
  }
  if (type == GDK_BUTTON_RELEASE &&
      (!d->event_mask.has(cppsh::EventMask::kPointerUp) || !d->callbacks.on_pointer_up)) {
    return FALSE;
  }

  GtkWidget* widget = GTK_WIDGET(self);
  GtkWidget* root = cppsh::linux_platform::cppsh_view_find_surface_root(widget);
  cppsh::PointerEvent ev;
  if (!cppsh::linux_platform::gdk_event_to_pointer_event(event, root, widget, 1, ev)) {
    return FALSE;
  }

  if (type == GDK_BUTTON_PRESS) {
    if (ev.button == 0) {
      ev.click_count =
          d->click_tracker.record_press(gdk_event_get_time(event), ev.client_x, ev.client_y);
    } else {
      ev.click_count = 1;
    }
    d->callbacks.on_pointer_down(d->node_id, ev);
  } else if (type == GDK_MOTION_NOTIFY) {
    d->callbacks.on_pointer_move(d->node_id, ev);
  } else if (type == GDK_BUTTON_RELEASE) {
    d->callbacks.on_pointer_up(d->node_id, ev);
  }

  return FALSE;
}

static void on_click_released(GtkGestureClick* gesture,
                              int /*n_press*/,
                              double x,
                              double y,
                              gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data) return;
  int w = gtk_widget_get_width(GTK_WIDGET(self));
  int h = gtk_widget_get_height(GTK_WIDGET(self));
  if (x >= 0.0 && y >= 0.0 && x <= static_cast<double>(w) && y <= static_cast<double>(h)) {
    bool claimed = false;
    if (gtk_widget_get_focusable(GTK_WIDGET(self))) {
      gtk_widget_grab_focus(GTK_WIDGET(self));
    }
    if (self->data->event_mask.has(cppsh::EventMask::kSpanPress) &&
        self->data->callbacks.on_span_press) {
      self->data->callbacks.on_span_press(
          self->data->node_id, static_cast<cppsh::Points>(x), static_cast<cppsh::Points>(y));
      claimed = true;
    }
    if (self->data->event_mask.has(cppsh::EventMask::kPress) &&
        self->data->callbacks.on_press) {
      self->data->callbacks.on_press(self->data->node_id);
      claimed = true;
    }
    if (claimed) {
      gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    }
  }
}

static GtkPositionType tooltip_position_from_placement(cppsh::PopoverPlacement p) noexcept {
  switch (p) {
    case cppsh::PopoverPlacement::BottomStart:
    case cppsh::PopoverPlacement::Bottom:
    case cppsh::PopoverPlacement::BottomEnd:
      return GTK_POS_BOTTOM;
    case cppsh::PopoverPlacement::LeftStart:
    case cppsh::PopoverPlacement::Left:
    case cppsh::PopoverPlacement::LeftEnd:
      return GTK_POS_LEFT;
    case cppsh::PopoverPlacement::RightStart:
    case cppsh::PopoverPlacement::Right:
    case cppsh::PopoverPlacement::RightEnd:
      return GTK_POS_RIGHT;
    case cppsh::PopoverPlacement::TopStart:
    case cppsh::PopoverPlacement::Top:
    case cppsh::PopoverPlacement::TopEnd:
      return GTK_POS_TOP;
  }
  return GTK_POS_TOP;
}

static void hide_tooltip(CppshView* self, bool record_warm) {
  if (!self || !self->data) return;
  auto* d = self->data;
  if (d->tooltip_timer_id != 0) {
    g_source_remove(d->tooltip_timer_id);
    d->tooltip_timer_id = 0;
  }
  if (d->tooltip_popover) {
    bool was_visible = gtk_widget_get_visible(d->tooltip_popover) != FALSE;
    gtk_popover_popdown(GTK_POPOVER(d->tooltip_popover));
    gtk_widget_unparent(d->tooltip_popover);
    d->tooltip_popover = nullptr;
    if (was_visible && record_warm && d->render_cache) {
      d->render_cache->last_tooltip_hide_us = g_get_monotonic_time();
    }
  }
}

static gboolean on_tooltip_timeout(gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self || !self->data) return G_SOURCE_REMOVE;
  auto* d = self->data;
  d->tooltip_timer_id = 0;
  if (!d->tooltip.has_value() || d->tooltip->content.empty() ||
      !gtk_widget_get_mapped(GTK_WIDGET(self))) {
    return G_SOURCE_REMOVE;
  }
  hide_tooltip(self, /*record_warm=*/false);

  GtkWidget* pop = gtk_popover_new();
  gtk_popover_set_autohide(GTK_POPOVER(pop), FALSE);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), TRUE);
  gtk_popover_set_position(GTK_POPOVER(pop), tooltip_position_from_placement(d->tooltip->placement));
  gtk_widget_set_can_target(pop, FALSE);
  gtk_widget_set_focusable(pop, FALSE);

  GtkWidget* label = gtk_label_new(d->tooltip->content.c_str());
  gtk_widget_set_margin_start(label, 6);
  gtk_widget_set_margin_end(label, 6);
  gtk_widget_set_margin_top(label, 3);
  gtk_widget_set_margin_bottom(label, 3);
  gtk_popover_set_child(GTK_POPOVER(pop), label);
  gtk_widget_set_parent(pop, GTK_WIDGET(self));
  d->tooltip_popover = pop;
  gtk_popover_popup(GTK_POPOVER(pop));
  return G_SOURCE_REMOVE;
}

static void schedule_tooltip(CppshView* self) {
  if (!self || !self->data) return;
  auto* d = self->data;
  if (!d->tooltip.has_value() || d->tooltip->content.empty()) return;
  if (d->tooltip_timer_id != 0) {
    g_source_remove(d->tooltip_timer_id);
    d->tooltip_timer_id = 0;
  }
  uint32_t delay = d->tooltip->delay_ms;
  constexpr gint64 kWarmGraceUs = 300000;  // 300ms warm tooltip scrub grace period
  if (d->render_cache && d->render_cache->last_tooltip_hide_us > 0 &&
      (g_get_monotonic_time() - d->render_cache->last_tooltip_hide_us) < kWarmGraceUs) {
    delay = std::min<uint32_t>(delay, 50);
  }
  d->tooltip_timer_id = g_timeout_add(delay, on_tooltip_timeout, self);
}

static void on_motion_enter(GtkEventControllerMotion*, double x, double y, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data) return;
  if (self->data->tooltip.has_value()) {
    schedule_tooltip(self);
  }
  if (self->data->event_mask.has(cppsh::EventMask::kNativeHover) &&
      self->data->callbacks.on_native_hover) {
    self->data->callbacks.on_native_hover(self->data->node_id, true);
  }
  if (self->data->event_mask.has(cppsh::EventMask::kSpanHover) &&
      self->data->callbacks.on_span_hover) {
    self->data->callbacks.on_span_hover(
        self->data->node_id, static_cast<cppsh::Points>(x), static_cast<cppsh::Points>(y), true);
  }
  if (self->data->event_mask.has(cppsh::EventMask::kHoverIn) && self->data->callbacks.on_hover_in) {
    self->data->callbacks.on_hover_in(self->data->node_id);
  }
}

static void on_motion_move(GtkEventControllerMotion*, double x, double y, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data) return;
  if (self->data->event_mask.has(cppsh::EventMask::kSpanHover) &&
      self->data->callbacks.on_span_hover) {
    self->data->callbacks.on_span_hover(
        self->data->node_id, static_cast<cppsh::Points>(x), static_cast<cppsh::Points>(y), true);
  }
}

static void on_motion_leave(GtkEventControllerMotion*, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data) return;
  hide_tooltip(self, /*record_warm=*/true);
  if (self->data->event_mask.has(cppsh::EventMask::kNativeHover) &&
      self->data->callbacks.on_native_hover) {
    self->data->callbacks.on_native_hover(self->data->node_id, false);
  }
  if (self->data->event_mask.has(cppsh::EventMask::kSpanHover) &&
      self->data->callbacks.on_span_hover) {
    self->data->callbacks.on_span_hover(self->data->node_id, -1.0f, -1.0f, false);
  }
  if (self->data->active_pressed) {
    self->data->active_pressed = false;
    if (self->data->callbacks.on_native_active) {
      self->data->callbacks.on_native_active(self->data->node_id, false);
    }
  }
  if (self->data->event_mask.has(cppsh::EventMask::kHoverOut) &&
      self->data->callbacks.on_hover_out) {
    self->data->callbacks.on_hover_out(self->data->node_id);
  }
}

static void on_active_gesture_pressed(GtkGestureClick*, int, double, double, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data) return;
  hide_tooltip(self, /*record_warm=*/false);
  if (!self->data->callbacks.on_native_active) return;
  self->data->active_pressed = true;
  self->data->callbacks.on_native_active(self->data->node_id, true);
}

static void on_active_gesture_released(GtkGestureClick*, int, double, double, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data || !self->data->active_pressed) return;
  self->data->active_pressed = false;
  if (self->data->callbacks.on_native_active) {
    self->data->callbacks.on_native_active(self->data->node_id, false);
  }
}

static void on_active_gesture_cancel(GtkGesture*, GdkEventSequence*, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data || !self->data->active_pressed) return;
  self->data->active_pressed = false;
  if (self->data->callbacks.on_native_active) {
    self->data->callbacks.on_native_active(self->data->node_id, false);
  }
}

static void cppsh_view_update_im_cursor(CppshView* self) {
  if (!self || !self->data || !self->data->im_context || !self->data->has_input_state) return;
  const auto* d = self->data;
  const auto& ist = d->input_state;
  const auto& bw = d->style.border_widths;
  float pl = ist.padding.left.value_or(10.0f) + bw.left;
  float pt = ist.padding.top.value_or(6.0f) + bw.top;
  GdkRectangle area{};
  area.x = static_cast<int>(std::lround(pl + ist.caret_rect.x - ist.scroll_offset.x));
  area.y = static_cast<int>(std::lround(pt + ist.caret_rect.y - ist.scroll_offset.y));
  area.width = std::max(1, static_cast<int>(std::lround(ist.caret_rect.width)));
  area.height = std::max(1, static_cast<int>(std::lround(ist.caret_rect.height)));
  gtk_im_context_set_cursor_location(d->im_context, &area);
}

static gboolean on_caret_blink(gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self || !self->data || !self->data->has_direct_focus) {
    if (self && self->data) self->data->caret_blink_id = 0;
    return G_SOURCE_REMOVE;
  }
  self->data->caret_visible = !self->data->caret_visible;
  gtk_widget_queue_draw(GTK_WIDGET(self));
  return G_SOURCE_CONTINUE;
}

static void restart_caret_blink(CppshView* self) {
  if (!self || !self->data) return;
  auto* d = self->data;
  if (d->caret_blink_id != 0) {
    g_source_remove(d->caret_blink_id);
    d->caret_blink_id = 0;
  }
  d->caret_visible = true;
  if (d->kind == cppsh::ViewKind::Input && d->has_direct_focus && d->input_props.editable) {
    d->caret_blink_id = g_timeout_add(530, on_caret_blink, self);
  }
}

static void on_focus_enter(GtkEventControllerFocus* ctrl, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d) return;
  bool is_direct = (gtk_event_controller_focus_is_focus(ctrl) != FALSE);
  if (!is_direct) return;
  d->has_direct_focus = true;
  if (d->kind == cppsh::ViewKind::Input) {
    if (d->im_context) {
      gtk_im_context_focus_in(d->im_context);
      cppsh_view_update_im_cursor(self);
    }
    restart_caret_blink(self);
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
  if (d->surface_on_focus) {
    d->surface_on_focus(d->node_id);
  } else if (d->event_mask.has(cppsh::EventMask::kFocus) && d->callbacks.on_focus) {
    d->callbacks.on_focus(d->node_id);
  }
}

static void on_focus_leave(GtkEventControllerFocus*, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || !d->has_direct_focus) return;
  d->has_direct_focus = false;
  if (d->kind == cppsh::ViewKind::Input) {
    if (d->caret_blink_id != 0) {
      g_source_remove(d->caret_blink_id);
      d->caret_blink_id = 0;
    }
    d->caret_visible = false;
    if (d->im_context) {
      gtk_im_context_focus_out(d->im_context);
    }
    if (!d->im_preedit.empty()) {
      d->im_preedit.clear();
      if (d->input_callbacks.on_ime_preedit) {
        d->input_callbacks.on_ime_preedit(d->node_id, {}, 0);
      }
    }
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
  if (d->surface_on_blur) {
    d->surface_on_blur(d->node_id);
  } else if (d->event_mask.has(cppsh::EventMask::kBlur) && d->callbacks.on_blur) {
    d->callbacks.on_blur(d->node_id);
  }
}

static void sync_focus_controller(CppshView* self) {
  if (!self || !self->data) return;
  auto* d = self->data;
  bool wants_focus = d->style.focusable || d->kind == cppsh::ViewKind::Input ||
                     d->event_mask.has(cppsh::EventMask::kFocus) ||
                     d->event_mask.has(cppsh::EventMask::kBlur);
  gtk_widget_set_focusable(GTK_WIDGET(self), wants_focus ? TRUE : FALSE);
  if (wants_focus) {
    if (!d->focus_ctrl) {
      GtkEventController* fctrl = gtk_event_controller_focus_new();
      g_signal_connect(fctrl, "enter", G_CALLBACK(on_focus_enter), self);
      g_signal_connect(fctrl, "leave", G_CALLBACK(on_focus_leave), self);
      gtk_widget_add_controller(GTK_WIDGET(self), fctrl);
      d->focus_ctrl = fctrl;
    }
  } else if (d->focus_ctrl) {
    gtk_widget_remove_controller(GTK_WIDGET(self), d->focus_ctrl);
    d->focus_ctrl = nullptr;
    d->has_direct_focus = false;
  }
}

static gboolean on_file_drop_received(GtkDropTarget*,
                                      const GValue* value,
                                      double x,
                                      double y,
                                      gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self || !self->data || !value) return FALSE;
  if (!self->data->event_mask.has(cppsh::EventMask::kFileDrop) ||
      !self->data->callbacks.on_file_drop) {
    return FALSE;
  }

  cppsh::FileDropEvent ev;
  ev.x = static_cast<cppsh::Points>(x);
  ev.y = static_cast<cppsh::Points>(y);

  if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
    auto* file_list = static_cast<GdkFileList*>(g_value_get_boxed(value));
    if (file_list) {
      GSList* files = gdk_file_list_get_files(file_list);
      for (GSList* l = files; l != nullptr; l = l->next) {
        auto* f = G_FILE(l->data);
        if (!f) continue;
        if (char* p = g_file_get_path(f)) {
          ev.paths.emplace_back(p);
          g_free(p);
        }
        if (char* u = g_file_get_uri(f)) {
          ev.uris.emplace_back(u);
          g_free(u);
        }
      }
      g_slist_free(files);
    }
  } else if (G_VALUE_HOLDS_STRING(value)) {
    const char* s = g_value_get_string(value);
    if (s) {
      ev = cppsh::linux_platform::parse_uri_list_drop(s, ev.x, ev.y);
    }
  } else {
    return FALSE;
  }

  if (ev.paths.empty() && ev.uris.empty()) return FALSE;
  self->data->callbacks.on_file_drop(self->data->node_id, std::move(ev));
  return TRUE;
}

static void on_overlay_backdrop_click(GtkGestureClick* /*gesture*/,
                                      int /*n_press*/,
                                      double x,
                                      double y,
                                      gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->kind != cppsh::ViewKind::Overlay || !d->overlay_props.dismiss_on_outside_press) {
    return;
  }
  for (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(self)); child != nullptr;
       child = gtk_widget_get_next_sibling(child)) {
    if (!CPPSH_IS_VIEW(child)) continue;
    const auto& f = CPPSH_VIEW(child)->data->frame;
    if (x >= f.x && x <= f.x + f.width && y >= f.y && y <= f.y + f.height) {
      return;
    }
  }
  if (d->callbacks.on_dismiss) {
    d->callbacks.on_dismiss(d->node_id);
  }
}

static void stop_scroll_anim(CppshView* self) {
  if (!self || !self->data) return;
  auto* d = self->data;
  d->scroll_anim_active = false;
  if (d->scroll_tick_id != 0) {
    gtk_widget_remove_tick_callback(GTK_WIDGET(self), d->scroll_tick_id);
    d->scroll_tick_id = 0;
  }
}

static gboolean on_scrollbar_fade_timeout(gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self || !self->data) return G_SOURCE_REMOVE;
  self->data->scrollbar_fade_id = 0;
  if (self->data->scrollbar_recent) {
    self->data->scrollbar_recent = false;
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
  return G_SOURCE_REMOVE;
}

static void bump_scrollbar_activity(CppshView* self) {
  if (!self || !self->data) return;
  auto* d = self->data;
  if (!d->scroll_config.shows_indicator) return;
  if (!d->scrollbar_recent) {
    d->scrollbar_recent = true;
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
  if (d->scrollbar_fade_id != 0) {
    g_source_remove(d->scrollbar_fade_id);
  }
  d->scrollbar_fade_id = g_timeout_add(900, on_scrollbar_fade_timeout, self);
}

static void emit_scroll_metrics(CppshView* self, float w, float h) {
  auto* d = self->data;
  if (!d) return;
  if (d->event_mask.has(cppsh::EventMask::kScroll) && d->callbacks.on_scroll) {
    d->callbacks.on_scroll(d->node_id,
                           cppsh::ScrollMetrics{
                               d->scroll_offset.x,
                               d->scroll_offset.y,
                               w,
                               h,
                               d->scroll_content_size.width,
                               d->scroll_content_size.height,
                           });
  }
}

static gboolean on_scroll_anim_tick(GtkWidget* widget,
                                    GdkFrameClock* clock,
                                    gpointer /*user_data*/) {
  auto* self = CPPSH_VIEW(widget);
  auto* d = self ? self->data : nullptr;
  if (!d || !d->scroll_anim_active) {
    if (d) d->scroll_tick_id = 0;
    return G_SOURCE_REMOVE;
  }

  gint64 now_us = clock ? gdk_frame_clock_get_frame_time(clock) : g_get_monotonic_time();
  if (d->scroll_anim_start_us == 0) {
    d->scroll_anim_start_us = now_us;
  }
  double elapsed = static_cast<double>(std::max<gint64>(0, now_us - d->scroll_anim_start_us));
  double dur = static_cast<double>(std::max<gint64>(1, d->scroll_anim_duration_us));
  double t = std::clamp(elapsed / dur, 0.0, 1.0);
  // Cubic ease-out: snappy start, crisp settle
  double inv = 1.0 - t;
  double eased = 1.0 - inv * inv * inv;

  float w = static_cast<float>(gtk_widget_get_width(widget));
  float h = static_cast<float>(gtk_widget_get_height(widget));
  if (w <= 0.0f) w = d->frame.width;
  if (h <= 0.0f) h = d->frame.height;

  cppsh::Point prev = d->scroll_offset;
  d->scroll_offset.x =
      d->scroll_anim_start.x +
      static_cast<float>(eased * static_cast<double>(d->scroll_anim_target.x - d->scroll_anim_start.x));
  d->scroll_offset.y =
      d->scroll_anim_start.y +
      static_cast<float>(eased * static_cast<double>(d->scroll_anim_target.y - d->scroll_anim_start.y));
  cppsh_view_clamp_scroll(self, w, h);

  if (std::fabs(d->scroll_offset.x - prev.x) > 0.01f ||
      std::fabs(d->scroll_offset.y - prev.y) > 0.01f) {
    gtk_widget_queue_allocate(widget);
    gtk_widget_queue_draw(widget);
    emit_scroll_metrics(self, w, h);
  }

  if (t >= 1.0 || (std::fabs(d->scroll_offset.x - d->scroll_anim_target.x) < 0.25f &&
                   std::fabs(d->scroll_offset.y - d->scroll_anim_target.y) < 0.25f)) {
    d->scroll_offset = d->scroll_anim_target;
    cppsh_view_clamp_scroll(self, w, h);
    d->scroll_anim_active = false;
    d->scroll_tick_id = 0;
    gtk_widget_queue_allocate(widget);
    gtk_widget_queue_draw(widget);
    emit_scroll_metrics(self, w, h);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

static void start_scroll_anim(CppshView* self, cppsh::Point target, gint64 duration_us) {
  auto* d = self->data;
  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
  if (w <= 0.0f) w = d->frame.width;
  if (h <= 0.0f) h = d->frame.height;

  float max_x = std::max(0.0f, d->scroll_content_size.width - w);
  float max_y = std::max(0.0f, d->scroll_content_size.height - h);
  target.x = std::clamp(target.x, 0.0f, max_x);
  target.y = std::clamp(target.y, 0.0f, max_y);

  if (std::fabs(target.x - d->scroll_offset.x) < 0.5f &&
      std::fabs(target.y - d->scroll_offset.y) < 0.5f) {
    stop_scroll_anim(self);
    d->scroll_offset = target;
    gtk_widget_queue_allocate(GTK_WIDGET(self));
    gtk_widget_queue_draw(GTK_WIDGET(self));
    return;
  }

  d->scroll_anim_start = d->scroll_offset;
  d->scroll_anim_target = target;
  GdkFrameClock* clock = gtk_widget_get_frame_clock(GTK_WIDGET(self));
  d->scroll_anim_start_us = clock ? gdk_frame_clock_get_frame_time(clock) : 0;
  d->scroll_anim_duration_us = duration_us;
  d->scroll_anim_active = true;
  if (d->scroll_tick_id == 0) {
    d->scroll_tick_id =
        gtk_widget_add_tick_callback(GTK_WIDGET(self), on_scroll_anim_tick, nullptr, nullptr);
  }
}

static bool point_in_scrollbar_gutter(const CppshViewData* d,
                                      float w,
                                      float h,
                                      double x,
                                      double y) noexcept {
  if (!d || d->kind != cppsh::ViewKind::Scroll || !d->scroll_config.shows_indicator) return false;
  constexpr double kGutter = 12.0;
  if (!d->scroll_config.horizontal && d->scroll_content_size.height > h + 1.0f) {
    return x >= static_cast<double>(w) - kGutter && x <= static_cast<double>(w) && y >= 0.0 &&
           y <= static_cast<double>(h);
  }
  if (d->scroll_config.horizontal && d->scroll_content_size.width > w + 1.0f) {
    return y >= static_cast<double>(h) - kGutter && y <= static_cast<double>(h) && x >= 0.0 &&
           x <= static_cast<double>(w);
  }
  return false;
}

static void on_scrollbar_motion(GtkEventControllerMotion* /*ctrl*/,
                                double x,
                                double y,
                                gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->kind != cppsh::ViewKind::Scroll) return;
  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
  bool over = point_in_scrollbar_gutter(d, w, h, x, y);
  if (over != d->scrollbar_hovered) {
    d->scrollbar_hovered = over;
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
}

static void on_scrollbar_leave(GtkEventControllerMotion* /*ctrl*/, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d) return;
  if (d->scrollbar_hovered) {
    d->scrollbar_hovered = false;
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
}

static void on_scrollbar_drag_begin(GtkGestureDrag* gesture,
                                    double start_x,
                                    double start_y,
                                    gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->kind != cppsh::ViewKind::Scroll) {
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
    return;
  }
  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
  if (!point_in_scrollbar_gutter(d, w, h, start_x, start_y)) {
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
    return;
  }

  gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  stop_scroll_anim(self);
  d->scrollbar_dragging = true;
  bump_scrollbar_activity(self);

  if (!d->scroll_config.horizontal && d->scroll_content_size.height > h + 1.0f) {
    float ch = d->scroll_content_size.height;
    float max_y = std::max(1.0f, ch - h);
    float thumb_h = std::max(28.0f, (h / ch) * h);
    float track = std::max(1.0f, h - thumb_h);
    float thumb_top = (d->scroll_offset.y / max_y) * track;
    if (start_y < thumb_top || start_y > thumb_top + thumb_h) {
      float ratio = std::clamp((static_cast<float>(start_y) - thumb_h * 0.5f) / track, 0.0f, 1.0f);
      d->scroll_offset.y = ratio * max_y;
      cppsh_view_clamp_scroll(self, w, h);
      gtk_widget_queue_allocate(GTK_WIDGET(self));
      emit_scroll_metrics(self, w, h);
    }
    d->scrollbar_drag_start_offset = d->scroll_offset.y;
  } else if (d->scroll_config.horizontal && d->scroll_content_size.width > w + 1.0f) {
    float cw = d->scroll_content_size.width;
    float max_x = std::max(1.0f, cw - w);
    float thumb_w = std::max(28.0f, (w / cw) * w);
    float track = std::max(1.0f, w - thumb_w);
    float thumb_left = (d->scroll_offset.x / max_x) * track;
    if (start_x < thumb_left || start_x > thumb_left + thumb_w) {
      float ratio = std::clamp((static_cast<float>(start_x) - thumb_w * 0.5f) / track, 0.0f, 1.0f);
      d->scroll_offset.x = ratio * max_x;
      cppsh_view_clamp_scroll(self, w, h);
      gtk_widget_queue_allocate(GTK_WIDGET(self));
      emit_scroll_metrics(self, w, h);
    }
    d->scrollbar_drag_start_offset = d->scroll_offset.x;
  }
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void on_scrollbar_drag_update(GtkGestureDrag* /*gesture*/,
                                     double offset_x,
                                     double offset_y,
                                     gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || !d->scrollbar_dragging) return;
  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
  cppsh::Point prev = d->scroll_offset;

  if (!d->scroll_config.horizontal && d->scroll_content_size.height > h + 1.0f) {
    float ch = d->scroll_content_size.height;
    float max_y = std::max(1.0f, ch - h);
    float thumb_h = std::max(28.0f, (h / ch) * h);
    float track = std::max(1.0f, h - thumb_h);
    d->scroll_offset.y =
        d->scrollbar_drag_start_offset + static_cast<float>(offset_y) * (max_y / track);
  } else if (d->scroll_config.horizontal && d->scroll_content_size.width > w + 1.0f) {
    float cw = d->scroll_content_size.width;
    float max_x = std::max(1.0f, cw - w);
    float thumb_w = std::max(28.0f, (w / cw) * w);
    float track = std::max(1.0f, w - thumb_w);
    d->scroll_offset.x =
        d->scrollbar_drag_start_offset + static_cast<float>(offset_x) * (max_x / track);
  }

  cppsh_view_clamp_scroll(self, w, h);
  if (std::fabs(d->scroll_offset.x - prev.x) > 0.01f ||
      std::fabs(d->scroll_offset.y - prev.y) > 0.01f) {
    bump_scrollbar_activity(self);
    gtk_widget_queue_allocate(GTK_WIDGET(self));
    gtk_widget_queue_draw(GTK_WIDGET(self));
    emit_scroll_metrics(self, w, h);
  }
}

static void on_scrollbar_drag_end(GtkGestureDrag* /*gesture*/,
                                  double /*offset_x*/,
                                  double /*offset_y*/,
                                  gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || !d->scrollbar_dragging) return;
  d->scrollbar_dragging = false;
  bump_scrollbar_activity(self);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

static gboolean on_scroll_event(GtkEventControllerScroll* controller,
                                double dx,
                                double dy,
                                gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->kind != cppsh::ViewKind::Scroll) return FALSE;

  GdkScrollUnit unit = gtk_event_controller_scroll_get_unit(controller);
  const bool is_surface_pixel = (unit == GDK_SCROLL_UNIT_SURFACE);
  const float step = is_surface_pixel ? 1.0f : 48.0f;

  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));

  // Smooth wheel glide for discrete mouse wheel notches when enabled.
  if (!is_surface_pixel && d->scroll_config.smooth_wheel) {
    cppsh::Point base = d->scroll_anim_active ? d->scroll_anim_target : d->scroll_offset;
    cppsh::Point target = base;
    if (d->scroll_config.horizontal) {
      double delta = (std::fabs(dx) > 0.001) ? dx : dy;
      target.x += static_cast<float>(delta) * step;
    } else {
      target.y += static_cast<float>(dy) * step;
    }
    float max_x = std::max(0.0f, d->scroll_content_size.width - w);
    float max_y = std::max(0.0f, d->scroll_content_size.height - h);
    target.x = std::clamp(target.x, 0.0f, max_x);
    target.y = std::clamp(target.y, 0.0f, max_y);
    if (std::fabs(target.x - d->scroll_offset.x) > 0.01f ||
        std::fabs(target.y - d->scroll_offset.y) > 0.01f) {
      bump_scrollbar_activity(self);
      start_scroll_anim(self, target, /*duration_us=*/140000);
      return TRUE;
    }
    return FALSE;
  }

  stop_scroll_anim(self);
  cppsh::Point prev = d->scroll_offset;
  if (d->scroll_config.horizontal) {
    double delta = (std::fabs(dx) > 0.001) ? dx : dy;
    d->scroll_offset.x += static_cast<float>(delta) * step;
  } else {
    d->scroll_offset.y += static_cast<float>(dy) * step;
  }

  cppsh_view_clamp_scroll(self, w, h);
  if (std::fabs(d->scroll_offset.x - prev.x) > 0.01f ||
      std::fabs(d->scroll_offset.y - prev.y) > 0.01f) {
    bump_scrollbar_activity(self);
    gtk_widget_queue_allocate(GTK_WIDGET(self));
    gtk_widget_queue_draw(GTK_WIDGET(self));
    emit_scroll_metrics(self, w, h);
    return TRUE;
  }
  return FALSE;
}

static gboolean on_input_scroll_event(GtkEventControllerScroll* controller,
                                      double dx,
                                      double dy,
                                      gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->kind != cppsh::ViewKind::Input || !d->has_input_state) return FALSE;
  if (!d->input_state.multiline) return FALSE;

  float step = 32.0f;
  GdkScrollUnit unit = gtk_event_controller_scroll_get_unit(controller);
  if (unit == GDK_SCROLL_UNIT_SURFACE) {
    step = 1.0f;
  }
  float ih = std::max(0.0f, static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self))) -
                                d->input_state.padding.top.value_or(6.0f) -
                                d->input_state.padding.bottom.value_or(6.0f) -
                                d->style.border_widths.top - d->style.border_widths.bottom);
  if (d->input_state.content_size.height <= ih + 1.0f) return FALSE;
  if (d->input_callbacks.on_scroll) {
    d->input_callbacks.on_scroll(
        d->node_id, static_cast<cppsh::Points>(dx) * step, static_cast<cppsh::Points>(dy) * step);
    return TRUE;
  }
  return FALSE;
}

static void on_input_im_commit(GtkIMContext*, const gchar* str, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || !str) return;
  if (d->im_in_key_press && d->im_preedit.empty()) {
    d->im_committed_in_key += str;
    return;
  }
  d->im_preedit.clear();
  if (d->input_callbacks.on_ime_commit) {
    d->input_callbacks.on_ime_commit(d->node_id, std::string(str));
  }
}

static void on_input_im_preedit_changed(GtkIMContext* ctx, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d) return;
  gchar* str = nullptr;
  PangoAttrList* attrs = nullptr;
  gint cursor_chars = 0;
  gtk_im_context_get_preedit_string(ctx, &str, &attrs, &cursor_chars);
  std::string pre = str ? str : "";
  uint32_t cursor_bytes = static_cast<uint32_t>(pre.size());
  if (str && !pre.empty()) {
    glong nchars = g_utf8_strlen(str, -1);
    glong clamped = std::clamp<glong>(cursor_chars, 0, nchars);
    const gchar* p = g_utf8_offset_to_pointer(str, clamped);
    cursor_bytes = static_cast<uint32_t>(p - str);
  }
  if (attrs) pango_attr_list_unref(attrs);
  g_free(str);

  d->im_preedit = pre;
  if (d->input_callbacks.on_ime_preedit) {
    d->input_callbacks.on_ime_preedit(d->node_id, std::move(pre), cursor_bytes);
  }
}

static void on_input_im_preedit_end(GtkIMContext*, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->im_preedit.empty()) return;
  d->im_preedit.clear();
  if (d->input_callbacks.on_ime_preedit) {
    d->input_callbacks.on_ime_preedit(d->node_id, {}, 0);
  }
}

// Async GTask image/SVG loader payload
struct AsyncImageJob {
  GWeakRef view_ref;
  std::weak_ptr<cppsh::linux_platform::SurfaceRenderCache> render_cache;  // main-thread callback only
  std::weak_ptr<const cppsh::Bundle> bundle;                               // worker-thread asset lookup
  std::string source;
  std::string cache_key;
  bool is_svg = false;
  float logical_w = 0.0f;
  float logical_h = 0.0f;
  float scale = 1.0f;
  cppsh::ResizeMode resize_mode = cppsh::ResizeMode::Cover;
  uint64_t gen = 0;

  AsyncImageJob(CppshView* v,
                std::weak_ptr<cppsh::linux_platform::SurfaceRenderCache> cache,
                std::weak_ptr<const cppsh::Bundle> app_bundle,
                std::string src,
                std::string ckey,
                bool svg,
                float lw,
                float lh,
                float sc,
                cppsh::ResizeMode rm,
                uint64_t g)
      : render_cache(std::move(cache)),
        bundle(std::move(app_bundle)),
        source(std::move(src)),
        cache_key(std::move(ckey)),
        is_svg(svg),
        logical_w(lw),
        logical_h(lh),
        scale(sc),
        resize_mode(rm),
        gen(g) {
    g_weak_ref_init(&view_ref, v);
  }
  ~AsyncImageJob() { g_weak_ref_clear(&view_ref); }
};

static void async_image_worker(GTask* task,
                               gpointer /*source_object*/,
                               gpointer task_data,
                               GCancellable* /*cancellable*/) {
  auto* job = static_cast<AsyncImageJob*>(task_data);
  if (job->source.starts_with("asset://")) {
    auto bundle = job->bundle.lock();
    auto bytes = bundle ? bundle->resolve_asset(job->source)
                        : std::optional<std::span<const uint8_t>>{};
    if (!bytes) {
      g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                              "Bundled asset not found: %s", job->source.c_str());
      return;
    }
    if (job->is_svg) {
      std::string err_msg;
      GdkTexture* tex = cppsh::linux_platform::rasterize_svg_bytes_to_texture(
          *bytes, job->logical_w, job->logical_h, job->scale, job->resize_mode, &err_msg);
      if (!tex) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", err_msg.c_str());
      } else {
        g_task_return_pointer(task, tex, g_object_unref);
      }
      return;
    }
    GError* err = nullptr;
    GBytes* gbytes = g_bytes_new(bytes->data(), bytes->size());
    GdkTexture* tex = gdk_texture_new_from_bytes(gbytes, &err);
    g_bytes_unref(gbytes);
    if (err) g_task_return_error(task, err);
    else g_task_return_pointer(task, tex, g_object_unref);
    return;
  }

  if (job->is_svg) {
    std::string err_msg;
    GdkTexture* tex = cppsh::linux_platform::rasterize_svg_to_texture(
        job->source, job->logical_w, job->logical_h, job->scale, job->resize_mode, &err_msg);
    if (!tex) {
      g_task_return_new_error(
          task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", err_msg.empty() ? "SVG rasterization failed" : err_msg.c_str());
    } else {
      g_task_return_pointer(task, tex, g_object_unref);
    }
    return;
  }

  GError* err = nullptr;
  GdkTexture* tex = nullptr;
  if (job->source.starts_with("file://")) {
    char* filename = g_filename_from_uri(job->source.c_str(), nullptr, &err);
    if (filename) {
      tex = gdk_texture_new_from_filename(filename, &err);
      g_free(filename);
    }
  } else {
    tex = gdk_texture_new_from_filename(job->source.c_str(), &err);
  }
  if (err) {
    g_task_return_error(task, err);
  } else {
    g_task_return_pointer(task, tex, g_object_unref);
  }
}

static void async_image_finished(GObject* /*source*/, GAsyncResult* res, gpointer user_data) {
  auto* job = static_cast<AsyncImageJob*>(user_data);
  GError* err = nullptr;
  auto* tex = static_cast<GdkTexture*>(g_task_propagate_pointer(G_TASK(res), &err));
  if (err) {
    std::fprintf(stderr,
                 "[cppsh-linux] failed to load media '%s': %s\n",
                 job->source.size() > 80 ? (job->source.substr(0, 80) + "...").c_str()
                                         : job->source.c_str(),
                 err->message);
    g_error_free(err);
  } else if (tex) {
    if (auto cache = job->render_cache.lock()) {
      cache->put_texture(job->cache_key, tex);
    }
    if (auto* obj = g_weak_ref_get(&job->view_ref)) {
      auto* self = CPPSH_VIEW(obj);
      if (self->data && self->data->image_load_gen == job->gen &&
          self->data->loaded_texture_key == job->cache_key) {
        if (self->data->texture) g_object_unref(self->data->texture);
        self->data->texture = GDK_TEXTURE(g_object_ref(tex));
        self->data->texture_scale = job->is_svg ? job->scale : 1.0f;
        gtk_widget_queue_draw(GTK_WIDGET(self));
      }
      g_object_unref(obj);
    }
    g_object_unref(tex);
  }
  delete job;
}

static float cppsh_view_get_effective_scale(CppshView* self) noexcept {
  if (!self || !self->data) return 1.0f;
  auto* d = self->data;
  if (d->has_explicit_scale && std::isfinite(d->scale_factor) && d->scale_factor > 0.0f) {
    return d->scale_factor;
  }
  if (GtkNative* native = gtk_widget_get_native(GTK_WIDGET(self))) {
    if (GdkSurface* surf = gtk_native_get_surface(native)) {
      double frac = gdk_surface_get_scale(surf);
      if (std::isfinite(frac) && frac > 0.0) {
        return static_cast<float>(frac);
      }
    }
  }
  return static_cast<float>(std::max(1, gtk_widget_get_scale_factor(GTK_WIDGET(self))));
}

static void cppsh_view_refresh_media(CppshView* self, bool source_changed) {
  if (!self || !self->data) return;
  auto* d = self->data;
  if (d->kind != cppsh::ViewKind::Image && d->kind != cppsh::ViewKind::Icon) return;

  const std::string& source =
      (d->kind == cppsh::ViewKind::Icon) ? d->icon_props.source : d->image_props.source;
  cppsh::ResizeMode rmode =
      (d->kind == cppsh::ViewKind::Icon) ? d->icon_props.resize_mode : d->image_props.resize_mode;

  if (source.empty()) {
    ++d->image_load_gen;
    if (d->texture) {
      g_object_unref(d->texture);
      d->texture = nullptr;
    }
    d->texture_scale = 1.0f;
    d->loaded_image_source.clear();
    d->loaded_texture_key.clear();
    gtk_widget_queue_draw(GTK_WIDGET(self));
    return;
  }

  bool svg = cppsh::linux_platform::is_svg_source(source);
  float scale = cppsh_view_get_effective_scale(self);
  float lw = (d->frame.width > 0.0f)
                 ? d->frame.width
                 : static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float lh = (d->frame.height > 0.0f)
                 ? d->frame.height
                 : static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
  if (d->kind == cppsh::ViewKind::Icon) {
    if (lw <= 0.0f && d->icon_props.size > 0.0f) lw = d->icon_props.size;
    if (lh <= 0.0f && d->icon_props.size > 0.0f) lh = d->icon_props.size;
  }

  std::string cache_key = svg ? cppsh::linux_platform::make_svg_texture_cache_key(
                                    source, lw, lh, scale, rmode)
                              : (std::string("img:") + source);

  if (!source_changed && cache_key == d->loaded_texture_key) {
    return;
  }

  ++d->image_load_gen;
  if (source_changed && d->texture) {
    g_object_unref(d->texture);
    d->texture = nullptr;
    d->texture_scale = 1.0f;
  }
  d->loaded_image_source = source;
  d->loaded_texture_key = cache_key;

  // 1. Check per-Surface texture cache first (O(1))
  if (GdkTexture* cached = d->render_cache ? d->render_cache->get_texture(cache_key) : nullptr) {
    if (d->texture) g_object_unref(d->texture);
    d->texture = cached;
    d->texture_scale = svg ? scale : 1.0f;
    gtk_widget_queue_draw(GTK_WIDGET(self));
    return;
  }

  // 2. Decode/rasterize off the main thread via GTK's GTask thread pool!
  auto* job = new AsyncImageJob(
      self, d->render_cache, d->render_cache ? d->render_cache->bundle : nullptr,
      source, cache_key, svg, lw, lh, scale, rmode, d->image_load_gen);
  GTask* task = g_task_new(nullptr, nullptr, async_image_finished, job);
  g_task_set_task_data(task, job, nullptr);
  g_task_run_in_thread(task, async_image_worker);
  g_object_unref(task);
}

static void on_media_scale_notify(GObject* obj, GParamSpec*, gpointer) {
  auto* self = CPPSH_VIEW(obj);
  if (!self || !self->data) return;
  if (!self->data->loaded_image_source.empty() &&
      cppsh::linux_platform::is_svg_source(self->data->loaded_image_source)) {
    cppsh_view_refresh_media(self, /*source_changed=*/false);
  }
}

namespace cppsh::linux_platform {

int32_t ClickTracker::record_press(guint32 event_time, Points x, Points y) noexcept {
  gint dbl_time = 400;
  gint dbl_dist = 5;
  if (GtkSettings* settings = gtk_settings_get_default()) {
    g_object_get(settings,
                 "gtk-double-click-time",
                 &dbl_time,
                 "gtk-double-click-distance",
                 &dbl_dist,
                 nullptr);
  }
  float dx = x - last_x;
  float dy = y - last_y;
  bool within_time =
      (click_count > 0) && (event_time >= last_press_time) &&
      (event_time - last_press_time <= static_cast<guint32>(std::max(100, dbl_time)));
  bool within_dist = (dx * dx + dy * dy) <= static_cast<float>(dbl_dist * dbl_dist);
  click_count = (within_time && within_dist) ? ((click_count % 3) + 1) : 1;
  last_press_time = event_time;
  last_x = x;
  last_y = y;
  return click_count;
}

GtkWidget* cppsh_view_find_surface_root(GtkWidget* widget) {
  return find_surface_root_view(widget);
}

bool gdk_event_to_pointer_event(GdkEvent* event,
                                GtkWidget* root_widget,
                                GtkWidget* target_widget,
                                int32_t pointer_id,
                                PointerEvent& out) {
  double sx = 0.0;
  double sy = 0.0;
  if (!event || !gdk_event_get_position(event, &sx, &sy)) return false;

  GtkWidget* ref_widget = target_widget ? target_widget : root_widget;
  GtkNative* native = ref_widget ? gtk_widget_get_native(ref_widget) : nullptr;
  if (!native) return false;
  double nx = 0.0;
  double ny = 0.0;
  gtk_native_get_surface_transform(native, &nx, &ny);

  graphene_point_t native_pt{static_cast<float>(sx - nx), static_cast<float>(sy - ny)};
  graphene_point_t vp_pt = native_pt;
  if (root_widget) {
    (void)gtk_widget_compute_point(GTK_WIDGET(native), root_widget, &native_pt, &vp_pt);
  }
  graphene_point_t local_pt = vp_pt;
  if (target_widget) {
    (void)gtk_widget_compute_point(GTK_WIDGET(native), target_widget, &native_pt, &local_pt);
  }

  GdkModifierType state = gdk_event_get_modifier_state(event);
  out.x = local_pt.x;
  out.y = local_pt.y;
  out.client_x = vp_pt.x;
  out.client_y = vp_pt.y;
  out.buttons = gdk_modifiers_to_buttons(state);
  out.pointer_id = pointer_id;
  out.ctrl = (state & GDK_CONTROL_MASK) != 0;
  out.shift = (state & GDK_SHIFT_MASK) != 0;
  out.alt = (state & GDK_ALT_MASK) != 0;
  out.meta = (state & GDK_SUPER_MASK) != 0;

  GdkEventType type = gdk_event_get_event_type(event);
  if (type == GDK_MOTION_NOTIFY) {
    out.button = -1;
  } else if (type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE) {
    uint32_t bit = 0;
    out.button = gdk_button_to_w3c(gdk_button_event_get_button(event), bit);
    if (type == GDK_BUTTON_PRESS) {
      out.buttons |= bit;
    } else {
      out.buttons &= ~bit;
    }
  }
  return true;
}

void cppsh_view_restart_caret_blink(CppshView* self) {
  restart_caret_blink(self);
}

SurfaceRenderCache::~SurfaceRenderCache() {
  clear();
}

PangoFont* SurfaceRenderCache::get_font(PangoContext* ctx, const std::string& desc_str) {
  if (!ctx || desc_str.empty()) return nullptr;
  auto it = fonts_.find(desc_str);
  if (it != fonts_.end()) return it->second;

  PangoFontDescription* desc = pango_font_description_from_string(desc_str.c_str());
  if (!desc) return nullptr;
  PangoFont* font = pango_context_load_font(ctx, desc);
  pango_font_description_free(desc);
  if (!font) return nullptr;

  if (fonts_.size() >= 256) {
    for (auto& [_, f] : fonts_) g_object_unref(f);
    fonts_.clear();
  }
  fonts_[desc_str] = font;
  return font;
}

GdkTexture* SurfaceRenderCache::get_texture(const std::string& key) {
  auto it = textures_.find(key);
  if (it == textures_.end()) return nullptr;
  return GDK_TEXTURE(g_object_ref(it->second));
}

void SurfaceRenderCache::put_texture(const std::string& key, GdkTexture* tex) {
  if (!tex) return;
  if (auto it = textures_.find(key); it != textures_.end()) {
    g_object_unref(it->second);
    it->second = GDK_TEXTURE(g_object_ref(tex));
    return;
  }
  if (textures_.size() >= 128) {
    auto first = textures_.begin();
    g_object_unref(first->second);
    textures_.erase(first);
  }
  textures_.emplace(key, GDK_TEXTURE(g_object_ref(tex)));
}

void SurfaceRenderCache::clear() {
  font_context = nullptr;
  for (auto& [_, f] : fonts_) g_object_unref(f);
  fonts_.clear();
  for (auto& [_, t] : textures_) g_object_unref(t);
  textures_.clear();
}

CppshView* cppsh_view_new(NodeId id,
                          ViewKind kind,
                          std::shared_ptr<SurfaceRenderCache> render_cache) {
  auto* self = CPPSH_VIEW(g_object_new(CPPSH_TYPE_VIEW, nullptr));
  self->data->node_id = id;
  self->data->kind = kind;
  self->data->render_cache =
      render_cache ? std::move(render_cache) : std::make_shared<SurfaceRenderCache>();

  if (kind == ViewKind::Scroll) {
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
    GtkEventController* scroll_ctrl = gtk_event_controller_scroll_new(
        static_cast<GtkEventControllerScrollFlags>(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES));
    g_signal_connect(scroll_ctrl, "scroll", G_CALLBACK(on_scroll_event), self);
    gtk_widget_add_controller(GTK_WIDGET(self), scroll_ctrl);

    GtkEventController* sb_motion = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(sb_motion, GTK_PHASE_CAPTURE);
    g_signal_connect(sb_motion, "enter", G_CALLBACK(on_scrollbar_motion), self);
    g_signal_connect(sb_motion, "motion", G_CALLBACK(on_scrollbar_motion), self);
    g_signal_connect(sb_motion, "leave", G_CALLBACK(on_scrollbar_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), sb_motion);

    GtkGesture* sb_drag = gtk_gesture_drag_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(sb_drag), GDK_BUTTON_PRIMARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(sb_drag), GTK_PHASE_CAPTURE);
    g_signal_connect(sb_drag, "drag-begin", G_CALLBACK(on_scrollbar_drag_begin), self);
    g_signal_connect(sb_drag, "drag-update", G_CALLBACK(on_scrollbar_drag_update), self);
    g_signal_connect(sb_drag, "drag-end", G_CALLBACK(on_scrollbar_drag_end), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(sb_drag));
  } else if (kind == ViewKind::Input) {
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_focusable(GTK_WIDGET(self), TRUE);

    GtkIMContext* im = gtk_im_multicontext_new();
    gtk_im_context_set_client_widget(im, GTK_WIDGET(self));
    gtk_im_context_set_use_preedit(im, TRUE);
    g_signal_connect(im, "commit", G_CALLBACK(on_input_im_commit), self);
    g_signal_connect(im, "preedit-changed", G_CALLBACK(on_input_im_preedit_changed), self);
    g_signal_connect(im, "preedit-end", G_CALLBACK(on_input_im_preedit_end), self);
    self->data->im_context = im;

    GtkEventController* scroll_ctrl = gtk_event_controller_scroll_new(
        static_cast<GtkEventControllerScrollFlags>(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL));
    g_signal_connect(scroll_ctrl, "scroll", G_CALLBACK(on_input_scroll_event), self);
    gtk_widget_add_controller(GTK_WIDGET(self), scroll_ctrl);

    sync_focus_controller(self);
    cppsh_view_sync_cursor(self);
  } else if (kind == ViewKind::Overlay) {
    GtkGesture* gesture = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), GDK_BUTTON_PRIMARY);
    g_signal_connect(gesture, "released", G_CALLBACK(on_overlay_backdrop_click), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(gesture));
  } else if (kind == ViewKind::Image || kind == ViewKind::Icon) {
    g_signal_connect(self, "notify::scale-factor", G_CALLBACK(on_media_scale_notify), nullptr);
  }

  return self;
}

static cppsh::LayoutAnimationConfig resolve_layout_animation(CppshView* self) noexcept {
  for (GtkWidget* w = GTK_WIDGET(self); w != nullptr; w = gtk_widget_get_parent(w)) {
    if (!CPPSH_IS_VIEW(w)) break;
    auto* cv = CPPSH_VIEW(w);
    if (cv && cv->data && cv->data->layout_animation.active()) {
      return cv->data->layout_animation;
    }
  }
  return cppsh::LayoutAnimationConfig{};
}

static gboolean cppsh_view_frame_tick(GtkWidget* widget,
                                      GdkFrameClock* frame_clock,
                                      gpointer /*user_data*/) {
  auto* self = CPPSH_VIEW(widget);
  auto* d = self ? self->data : nullptr;
  if (!d || !d->frame_transition || !d->frame_transition->is_running()) {
    if (d) d->frame_tick_id = 0;
    return G_SOURCE_REMOVE;
  }
  const double now_ms =
      static_cast<double>(frame_clock ? gdk_frame_clock_get_frame_time(frame_clock)
                                      : g_get_monotonic_time()) /
      1000.0;
  if (d->frame_transition->step(now_ms)) {
    d->frame = d->frame_transition->current();
    if (GtkWidget* parent = gtk_widget_get_parent(widget)) {
      gtk_widget_queue_allocate(parent);
    }
    gtk_widget_queue_draw(widget);
  }
  if (!d->frame_transition->is_running()) {
    d->frame_tick_id = 0;
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

void cppsh_view_set_layout_animation(CppshView* self, LayoutAnimationConfig config) {
  if (!self || !self->data) return;
  self->data->layout_animation = config;
}

void cppsh_view_set_frame(CppshView* self, Bounds frame) {
  if (!self || !self->data) return;
  auto* d = self->data;
  bool width_changed = std::fabs(d->frame.width - frame.width) > 0.01f;
  bool height_changed = std::fabs(d->frame.height - frame.height) > 0.01f;

  if (!d->has_frame) {
    d->has_frame = true;
    d->frame = frame;
    if (d->frame_transition) {
      d->frame_transition->reset(frame);
    }
  } else {
    cppsh::LayoutAnimationConfig la = resolve_layout_animation(self);
    if (la.active() || d->frame_transition) {
      if (!d->frame_transition) {
        d->frame_transition = std::make_unique<cppsh::FrameTransitionState>();
        d->frame_transition->reset(d->frame);
      }
      GdkFrameClock* clock = gtk_widget_get_frame_clock(GTK_WIDGET(self));
      const double now_ms =
          static_cast<double>(clock ? gdk_frame_clock_get_frame_time(clock)
                                    : g_get_monotonic_time()) /
          1000.0;
      bool running = d->frame_transition->set_target(frame, la, now_ms);
      d->frame = d->frame_transition->current();
      if (running) {
        if (d->frame_tick_id == 0) {
          d->frame_tick_id = gtk_widget_add_tick_callback(
              GTK_WIDGET(self), cppsh_view_frame_tick, nullptr, nullptr);
        }
      } else if (d->frame_tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), d->frame_tick_id);
        d->frame_tick_id = 0;
      }
    } else {
      d->frame = frame;
    }
  }

  if (width_changed && d->kind == ViewKind::Text && d->prepared_text &&
      !d->prepared_text->has_shaped_runs) {
    d->text_nodes_built = false;
  }
  if ((width_changed || height_changed) &&
      (d->kind == ViewKind::Image || d->kind == ViewKind::Icon) &&
      !d->loaded_image_source.empty() && is_svg_source(d->loaded_image_source)) {
    cppsh_view_refresh_media(self, /*source_changed=*/false);
  }
  if (GtkWidget* parent = gtk_widget_get_parent(GTK_WIDGET(self))) {
    gtk_widget_queue_allocate(parent);
  }
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

static gboolean cppsh_view_transition_tick(GtkWidget* widget,
                                           GdkFrameClock* frame_clock,
                                           gpointer /*user_data*/) {
  auto* self = CPPSH_VIEW(widget);
  auto* d = self ? self->data : nullptr;
  if (!d || !d->style_transition || !d->style_transition->is_running()) {
    if (d) d->transition_tick_id = 0;
    return G_SOURCE_REMOVE;
  }
  const double now_ms =
      static_cast<double>(frame_clock ? gdk_frame_clock_get_frame_time(frame_clock)
                                      : g_get_monotonic_time()) /
      1000.0;
  if (d->style_transition->step(now_ms)) {
    d->style = d->style_transition->current();
    gtk_widget_queue_draw(widget);
  }
  if (!d->style_transition->is_running()) {
    d->transition_tick_id = 0;
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

void cppsh_view_set_style(CppshView* self, ViewStyle style) {
  if (!self || !self->data) return;
  auto* d = self->data;

  if (!d->has_style) {
    d->has_style = true;
    d->style = style;
    if (d->style_transition) {
      d->style_transition->reset(style);
    }
  } else if (d->style_transition || style.transition().active()) {
    if (!d->style_transition) {
      d->style_transition = std::make_unique<cppsh::StyleTransitionState>();
      d->style_transition->reset(d->style);
    }
    GdkFrameClock* clock = gtk_widget_get_frame_clock(GTK_WIDGET(self));
    const double now_ms =
        static_cast<double>(clock ? gdk_frame_clock_get_frame_time(clock)
                                  : g_get_monotonic_time()) /
        1000.0;
    bool running = d->style_transition->set_target(style, now_ms);
    d->style = d->style_transition->current();
    if (running) {
      if (d->transition_tick_id == 0) {
        d->transition_tick_id = gtk_widget_add_tick_callback(
            GTK_WIDGET(self), cppsh_view_transition_tick, nullptr, nullptr);
      }
    } else if (d->transition_tick_id != 0) {
      gtk_widget_remove_tick_callback(GTK_WIDGET(self), d->transition_tick_id);
      d->transition_tick_id = 0;
    }
  } else {
    d->style = style;
  }

  if (d->kind != ViewKind::Scroll && d->kind != ViewKind::Input) {
    const bool allow_outset_paint = d->style.outline().visible() ||
                                    (d->style.box_shadow.has_value() && !d->style.box_shadow->inset);
    gtk_widget_set_overflow(
        GTK_WIDGET(self),
        (d->style.overflow == Overflow::Hidden && !allow_outset_paint) ? GTK_OVERFLOW_HIDDEN
                                                                       : GTK_OVERFLOW_VISIBLE);
  }
  gtk_widget_set_can_target(GTK_WIDGET(self), d->style.pointer_events_none ? FALSE : TRUE);
  sync_focus_controller(self);
  cppsh_view_sync_cursor(self);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_anim_transform(CppshView* self, AnimTransform transform) {
  if (!self || !self->data) return;
  if (self->data->anim_transform == transform) return;
  self->data->anim_transform = transform;
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_text_layout(CppshView* self, std::shared_ptr<const PreparedText> layout) {
  if (!self || !self->data) return;
  self->data->prepared_text = std::move(layout);
  clear_cached_text(self->data);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_text_selectable(CppshView* self, bool selectable) {
  if (!self || !self->data) return;
  if (self->data->text_selectable == selectable) return;
  self->data->text_selectable = selectable;
  cppsh_view_sync_cursor(self);
}

void cppsh_view_set_text_selection(CppshView* self, std::vector<Bounds> rects, Color color) {
  if (!self || !self->data) return;
  self->data->selection_rects = std::move(rects);
  self->data->selection_color = color;
  // Selection highlight updates NEVER rebuild cached GskTextNodes or trigger relayout!
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_scroll_config(CppshView* self, ScrollConfig config) {
  if (!self || !self->data) return;
  self->data->scroll_config = config;
  gtk_widget_queue_allocate(GTK_WIDGET(self));
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_scroll_content_size(CppshView* self, Size content_size) {
  if (!self || !self->data) return;
  self->data->scroll_content_size = content_size;
  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
  if (w <= 0.0f) w = self->data->frame.width;
  if (h <= 0.0f) h = self->data->frame.height;
  cppsh_view_clamp_scroll(self, w, h);
  gtk_widget_queue_allocate(GTK_WIDGET(self));
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_scroll_offset(CppshView* self, Point offset, bool animated) {
  if (!self || !self->data || self->data->kind != ViewKind::Scroll) return;
  if (animated) {
    bump_scrollbar_activity(self);
    start_scroll_anim(self, offset, /*duration_us=*/180000);
    return;
  }
  stop_scroll_anim(self);
  self->data->scroll_offset = offset;
  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
  if (w <= 0.0f) w = self->data->frame.width;
  if (h <= 0.0f) h = self->data->frame.height;
  cppsh_view_clamp_scroll(self, w, h);
  gtk_widget_queue_allocate(GTK_WIDGET(self));
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_input_props(CppshView* self, InputProps props) {
  if (!self || !self->data) return;
  self->data->input_props = std::move(props);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_input_state(CppshView* self, InputRenderState state) {
  if (!self || !self->data) return;
  auto* d = self->data;
  bool text_changed = !d->has_input_state || d->input_state.text_layout != state.text_layout;
  if (text_changed && d->has_input_state && d->input_state.text_layout && state.text_layout) {
    text_changed = !(*d->input_state.text_layout == *state.text_layout);
  }
  bool caret_moved = !d->has_input_state ||
                     !d->input_state.caret_rect.approx_equal(state.caret_rect) ||
                     d->input_state.scroll_offset != state.scroll_offset;

  d->input_state = std::move(state);
  d->has_input_state = true;
  if (text_changed) {
    clear_cached_text(d);
  }
  if (caret_moved || text_changed) {
    if (d->has_direct_focus) {
      restart_caret_blink(self);
    }
    cppsh_view_update_im_cursor(self);
  }
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_input_callbacks(CppshView* self, InputEventCallbacks callbacks) {
  if (!self || !self->data) return;
  self->data->input_callbacks = std::move(callbacks);
}

bool cppsh_view_filter_input_key(CppshView* self,
                                 GdkEvent* event,
                                 guint keyval,
                                 GdkModifierType mods,
                                 std::string& out_committed_text) {
  out_committed_text.clear();
  if (!self || !self->data || self->data->kind != ViewKind::Input) return true;
  auto* d = self->data;
  if (!d->im_context || !event) return true;

  // While actively composing CJK preedit, IME owns every keystroke (Enter/Space/Arrows/Backspace).
  if (!d->im_preedit.empty()) {
    gtk_im_context_filter_keypress(d->im_context, event);
    return false;
  }

  // Control/shortcut/navigation/Enter/Tab/Escape bypass GtkIMContext so onKeyDown + preventDefault()
  // and our editing engine handle them directly.
  bool has_cmd_mod = (mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)) != 0;
  bool is_nav_or_ctrl_key = false;
  switch (keyval) {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab:
    case GDK_KEY_Escape:
    case GDK_KEY_BackSpace:
    case GDK_KEY_Delete:
    case GDK_KEY_KP_Delete:
    case GDK_KEY_Insert:
    case GDK_KEY_KP_Insert:
    case GDK_KEY_Home:
    case GDK_KEY_KP_Home:
    case GDK_KEY_End:
    case GDK_KEY_KP_End:
    case GDK_KEY_Page_Up:
    case GDK_KEY_KP_Page_Up:
    case GDK_KEY_Page_Down:
    case GDK_KEY_KP_Page_Down:
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up:
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down:
    case GDK_KEY_Left:
    case GDK_KEY_KP_Left:
    case GDK_KEY_Right:
    case GDK_KEY_KP_Right:
      is_nav_or_ctrl_key = true;
      break;
    default:
      break;
  }
  if (has_cmd_mod || is_nav_or_ctrl_key) {
    return true;
  }

  d->im_in_key_press = true;
  d->im_committed_in_key.clear();
  gboolean handled = gtk_im_context_filter_keypress(d->im_context, event);
  d->im_in_key_press = false;

  if (!d->im_preedit.empty()) {
    return false;  // IME entered composition mode; preedit-changed already notified Engine.
  }
  if (handled) {
    if (!d->im_committed_in_key.empty()) {
      out_committed_text = std::move(d->im_committed_in_key);
      d->im_committed_in_key.clear();
      return true;  // Route single-key commit through onKeyDown (so preventDefault() works!).
    }
    return false;  // Dead key / intermediate IME state consumed.
  }
  return true;
}

void cppsh_view_set_image_props(CppshView* self, ImageProps props) {
  if (!self || !self->data) return;
  auto* d = self->data;
  bool source_changed = (props.source != d->loaded_image_source);
  d->image_props = std::move(props);
  cppsh_view_refresh_media(self, source_changed);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_icon_props(CppshView* self, IconProps props) {
  if (!self || !self->data) return;
  auto* d = self->data;
  bool source_changed = (props.source != d->loaded_image_source);
  d->icon_props = std::move(props);
  cppsh_view_refresh_media(self, source_changed);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_scale_factor(CppshView* self, float scale_factor) {
  if (!self || !self->data || !std::isfinite(scale_factor) || scale_factor <= 0.0f) return;
  auto* d = self->data;
  bool changed = !d->has_explicit_scale || std::fabs(d->scale_factor - scale_factor) > 0.001f;
  d->scale_factor = scale_factor;
  d->has_explicit_scale = true;
  if (changed && (d->kind == ViewKind::Image || d->kind == ViewKind::Icon) &&
      !d->loaded_image_source.empty() && is_svg_source(d->loaded_image_source)) {
    cppsh_view_refresh_media(self, /*source_changed=*/false);
  }
}

void cppsh_view_set_overlay_props(CppshView* self, OverlayProps props) {
  if (!self || !self->data) return;
  self->data->overlay_props = props;
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_attach_native_widget(
    CppshView* self,
    GtkWidget* native_widget,
    std::function<void(const std::unordered_map<std::string, NativeValue>&)> on_props) {
  if (!self || !self->data) return;
  auto* d = self->data;
  if (d->native_widget) {
    gtk_widget_unparent(d->native_widget);
    d->native_widget = nullptr;
  }
  d->native_widget = native_widget;
  d->on_native_props = std::move(on_props);
  if (d->native_widget) {
    gtk_widget_set_parent(d->native_widget, GTK_WIDGET(self));
    gtk_widget_queue_allocate(GTK_WIDGET(self));
  }
}

void cppsh_view_update_native_props(CppshView* self,
                                    const std::unordered_map<std::string, NativeValue>& props) {
  if (!self || !self->data) return;
  if (self->data->on_native_props) {
    self->data->on_native_props(props);
  }
}

void cppsh_view_set_event_mask(CppshView* self, EventMask mask, ViewEventCallbacks callbacks) {
  if (!self || !self->data) return;
  auto* d = self->data;
  d->event_mask = mask;
  d->callbacks = std::move(callbacks);

  // Press (including inline <Span onPress> inside a <Text> paragraph)
  if (mask.has(EventMask::kPress) || mask.has(EventMask::kSpanPress)) {
    if (!d->click_gesture) {
      GtkGesture* gesture = gtk_gesture_click_new();
      gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), GDK_BUTTON_PRIMARY);
      g_signal_connect(gesture, "released", G_CALLBACK(on_click_released), self);
      gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(gesture));
      d->click_gesture = gesture;
    }
  } else {
    if (d->click_gesture) {
      gtk_widget_remove_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(d->click_gesture));
      d->click_gesture = nullptr;
    }
  }

  // Native active state tracking (for activeStyle without requiring a JS handler)
  if (mask.has(EventMask::kNativeActive)) {
    if (!d->active_gesture) {
      GtkGesture* gesture = gtk_gesture_click_new();
      gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), GDK_BUTTON_PRIMARY);
      g_signal_connect(gesture, "pressed", G_CALLBACK(on_active_gesture_pressed), self);
      g_signal_connect(gesture, "released", G_CALLBACK(on_active_gesture_released), self);
      g_signal_connect(gesture, "cancel", G_CALLBACK(on_active_gesture_cancel), self);
      gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(gesture));
      d->active_gesture = gesture;
    }
  } else if (d->active_gesture) {
    if (d->active_pressed) {
      d->active_pressed = false;
      if (d->callbacks.on_native_active) d->callbacks.on_native_active(d->node_id, false);
    }
    gtk_widget_remove_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(d->active_gesture));
    d->active_gesture = nullptr;
  }

  // ContextMenu (secondary / right click)
  if (mask.has(EventMask::kContextMenu)) {
    if (!d->context_menu_gesture) {
      GtkGesture* gesture = gtk_gesture_click_new();
      gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), GDK_BUTTON_SECONDARY);
      g_signal_connect(gesture, "pressed", G_CALLBACK(on_context_menu_pressed), self);
      gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(gesture));
      d->context_menu_gesture = gesture;
    }
  } else if (d->context_menu_gesture) {
    gtk_widget_remove_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(d->context_menu_gesture));
    d->context_menu_gesture = nullptr;
  }

  // Pointer down / move / up (for non-Input views; Input uses its unified click/drag controller)
  bool wants_pointer = d->kind != ViewKind::Input &&
                       (mask.has(EventMask::kPointerDown) || mask.has(EventMask::kPointerMove) ||
                        mask.has(EventMask::kPointerUp));
  if (wants_pointer && !d->pointer_ctrl) {
    GtkEventController* pctrl = gtk_event_controller_legacy_new();
    g_signal_connect(pctrl, "event", G_CALLBACK(on_pointer_legacy_event), self);
    gtk_widget_add_controller(GTK_WIDGET(self), pctrl);
    d->pointer_ctrl = pctrl;
  } else if (!wants_pointer && d->pointer_ctrl) {
    gtk_widget_remove_controller(GTK_WIDGET(self), d->pointer_ctrl);
    d->pointer_ctrl = nullptr;
  }

  cppsh_view_sync_cursor(self);

  // Hover (Motion controller)
  bool wants_hover = mask.has(EventMask::kHoverIn) || mask.has(EventMask::kHoverOut) ||
                     mask.has(EventMask::kNativeHover) || mask.has(EventMask::kSpanHover) ||
                     d->tooltip.has_value();
  if (wants_hover && !d->motion_ctrl) {
    GtkEventController* mctrl = gtk_event_controller_motion_new();
    g_signal_connect(mctrl, "enter", G_CALLBACK(on_motion_enter), self);
    g_signal_connect(mctrl, "motion", G_CALLBACK(on_motion_move), self);
    g_signal_connect(mctrl, "leave", G_CALLBACK(on_motion_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), mctrl);
    d->motion_ctrl = mctrl;
  } else if (!wants_hover && d->motion_ctrl) {
    gtk_widget_remove_controller(GTK_WIDGET(self), d->motion_ctrl);
    d->motion_ctrl = nullptr;
  }

  // Focus controller
  sync_focus_controller(self);

  // OS File / URI drop target
  if (mask.has(EventMask::kFileDrop)) {
    if (!d->drop_target) {
      GtkDropTarget* dt = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY);
      GType gtypes[2] = {GDK_TYPE_FILE_LIST, G_TYPE_STRING};
      gtk_drop_target_set_gtypes(dt, gtypes, 2);
      g_signal_connect(dt, "drop", G_CALLBACK(on_file_drop_received), self);
      gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(dt));
      d->drop_target = dt;
    }
  } else if (d->drop_target) {
    gtk_widget_remove_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(d->drop_target));
    d->drop_target = nullptr;
  }
}

void cppsh_view_set_tooltip(CppshView* self, std::optional<TooltipConfig> tooltip) {
  if (!self || !self->data) return;
  auto* d = self->data;
  if (d->tooltip == tooltip) return;
  d->tooltip = std::move(tooltip);
  if (!d->tooltip.has_value()) {
    hide_tooltip(self, /*record_warm=*/false);
  }
  bool wants_hover = d->event_mask.has(EventMask::kHoverIn) ||
                     d->event_mask.has(EventMask::kHoverOut) ||
                     d->event_mask.has(EventMask::kNativeHover) ||
                     d->event_mask.has(EventMask::kSpanHover) || d->tooltip.has_value();
  if (wants_hover && !d->motion_ctrl) {
    GtkEventController* mctrl = gtk_event_controller_motion_new();
    g_signal_connect(mctrl, "enter", G_CALLBACK(on_motion_enter), self);
    g_signal_connect(mctrl, "motion", G_CALLBACK(on_motion_move), self);
    g_signal_connect(mctrl, "leave", G_CALLBACK(on_motion_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), mctrl);
    d->motion_ctrl = mctrl;
  } else if (!wants_hover && d->motion_ctrl) {
    gtk_widget_remove_controller(GTK_WIDGET(self), d->motion_ctrl);
    d->motion_ctrl = nullptr;
  }
}

void cppsh_view_set_focus_callbacks(CppshView* self,
                                    std::function<void(NodeId)> on_focus,
                                    std::function<void(NodeId)> on_blur) {
  if (!self || !self->data) return;
  self->data->surface_on_focus = std::move(on_focus);
  self->data->surface_on_blur = std::move(on_blur);
}

void cppsh_view_grab_focus(CppshView* self) {
  if (!self || !self->data) return;
  GtkWidget* target =
      (self->data->kind == ViewKind::Native && self->data->native_widget)
          ? self->data->native_widget
          : GTK_WIDGET(self);
  if (!gtk_widget_get_focusable(target)) {
    gtk_widget_set_focusable(target, TRUE);
  }
  gtk_widget_grab_focus(target);
}

void cppsh_view_set_resize_callback(CppshView* self, std::function<void(Size)> on_resize) {
  if (!self || !self->data) return;
  self->data->on_resize = std::move(on_resize);
}

NodeId cppsh_view_get_node_id(CppshView* self) {
  if (!self || !self->data) return kInvalidNodeId;
  return self->data->node_id;
}

ViewKind cppsh_view_get_kind(CppshView* self) {
  if (!self || !self->data) return ViewKind::View;
  return self->data->kind;
}

bool cppsh_view_has_native_widget(CppshView* self) {
  if (!self || !self->data) return false;
  return self->data->native_widget != nullptr;
}

bool cppsh_view_is_modal_overlay(CppshView* self) noexcept {
  return self && self->data && self->data->kind == cppsh::ViewKind::Overlay &&
         self->data->overlay_props.modal;
}

bool cppsh_view_dismisses_on_outside_press(CppshView* self) noexcept {
  return self && self->data && self->data->overlay_props.dismiss_on_outside_press;
}

bool cppsh_view_is_text_selectable(CppshView* self) noexcept {
  if (!self || !self->data) return false;
  return self->data->text_selectable;
}

bool cppsh_view_has_pointer_down_handler(CppshView* self) noexcept {
  if (!self || !self->data) return false;
  return self->data->event_mask.has(EventMask::kPointerDown);
}

const char* cppsh_cursor_to_gtk_name(Cursor cursor) noexcept {
  switch (cursor) {
    case Cursor::Auto:
      return nullptr;
    case Cursor::Default:
      return "default";
    case Cursor::Pointer:
      return "pointer";
    case Cursor::Text:
      return "text";
    case Cursor::ColResize:
      return "col-resize";
    case Cursor::RowResize:
      return "row-resize";
    case Cursor::Grab:
      return "grab";
    case Cursor::Grabbing:
      return "grabbing";
    case Cursor::NotAllowed:
      return "not-allowed";
  }
  return nullptr;
}

const char* cppsh_view_get_effective_cursor_name(CppshView* self) noexcept {
  if (!self || !self->data) return nullptr;
  const auto* d = self->data;
  if (d->cursor_override.has_value()) {
    return d->cursor_override->empty() ? nullptr : d->cursor_override->c_str();
  }
  if (const char* explicit_name = cppsh_cursor_to_gtk_name(d->style.cursor)) {
    return explicit_name;
  }
  if (d->text_selectable) {
    return "text";
  }
  if (d->event_mask.has(EventMask::kPress)) {
    return "pointer";
  }
  if (d->kind == ViewKind::Input) {
    return "text";
  }
  return nullptr;
}

void cppsh_view_set_cursor_override(CppshView* self, const char* cursor_name) {
  if (!self || !self->data) return;
  if (cursor_name) {
    self->data->cursor_override = std::string(cursor_name);
  } else {
    self->data->cursor_override.reset();
  }
  cppsh_view_sync_cursor(self);
}

}  // namespace cppsh::linux_platform
