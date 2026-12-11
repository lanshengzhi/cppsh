#include "cppsh/platform/linux/cppsh_view.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace {

struct CppshViewData {
  cppsh::NodeId node_id = cppsh::kInvalidNodeId;
  cppsh::ViewKind kind = cppsh::ViewKind::View;
  cppsh::Bounds frame;
  cppsh::ViewStyle style;
  cppsh::AnimTransform anim_transform;
  cppsh::EventMask event_mask;
  cppsh::linux_platform::ViewEventCallbacks callbacks;

  // Text
  std::shared_ptr<const cppsh::PreparedText> prepared_text;
  PangoLayout* cached_layout = nullptr;

  // Scroll
  cppsh::ScrollConfig scroll_config;
  cppsh::Size scroll_content_size;
  cppsh::Point scroll_offset;

  // Input (native GtkText for full IME / selection / clipboard)
  GtkWidget* input_widget = nullptr;
  cppsh::InputProps input_props;
  bool syncing_input = false;

  // Image
  cppsh::ImageProps image_props;
  std::string loaded_image_source;
  GdkTexture* texture = nullptr;

  // Overlay
  cppsh::OverlayProps overlay_props;

  // Native hosted GTK widget
  GtkWidget* native_widget = nullptr;
  std::function<void(const std::unordered_map<std::string, cppsh::NativeValue>&)> on_native_props;

  // Gestures & Resize
  GtkGesture* click_gesture = nullptr;
  std::function<void(cppsh::Size)> on_resize;
  int last_alloc_w = -1;
  int last_alloc_h = -1;
};

PangoWeight to_pango_weight(cppsh::FontWeight w) noexcept {
  switch (w) {
    case cppsh::FontWeight::Normal:
      return PANGO_WEIGHT_NORMAL;
    case cppsh::FontWeight::Medium:
      return PANGO_WEIGHT_MEDIUM;
    case cppsh::FontWeight::SemiBold:
      return PANGO_WEIGHT_SEMIBOLD;
    case cppsh::FontWeight::Bold:
      return PANGO_WEIGHT_BOLD;
  }
  return PANGO_WEIGHT_NORMAL;
}

guint16 to_u16_color(float c) noexcept {
  return static_cast<guint16>(std::lround(std::clamp(c, 0.0f, 1.0f) * 65535.0f));
}

}  // namespace

struct _CppshView {
  GtkWidget parent_instance;
  CppshViewData* data;
};

G_DEFINE_TYPE(CppshView, cppsh_view, GTK_TYPE_WIDGET)

static void cppsh_view_rebuild_layout(CppshView* self) {
  auto* d = self->data;
  if (!d) return;
  if (d->cached_layout) {
    g_object_unref(d->cached_layout);
    d->cached_layout = nullptr;
  }
  if (d->kind != cppsh::ViewKind::Text || !d->prepared_text ||
      d->prepared_text->content.empty()) {
    return;
  }
  PangoContext* pctx = gtk_widget_get_pango_context(GTK_WIDGET(self));
  if (!pctx) return;

  d->cached_layout = pango_layout_new(pctx);
  float wrap_w = (d->frame.width > 0.0f) ? d->frame.width : d->prepared_text->wrap_width;
  cppsh::linux_platform::configure_pango_layout(
      d->cached_layout, d->prepared_text->content, wrap_w);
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

  if (d->kind == cppsh::ViewKind::Input && d->input_widget) {
    float pl = d->input_props.padding.left.value_or(10.0f);
    float pr = d->input_props.padding.right.value_or(10.0f);
    float pt = d->input_props.padding.top.value_or(6.0f);
    float pb = d->input_props.padding.bottom.value_or(6.0f);
    int iw = std::max(0, static_cast<int>(std::lround(static_cast<float>(width) - pl - pr)));
    int ih = std::max(0, static_cast<int>(std::lround(static_cast<float>(height) - pt - pb)));
    graphene_point_t pt_pos{pl, pt};
    GskTransform* tr = gsk_transform_translate(nullptr, &pt_pos);
    gtk_widget_allocate(d->input_widget, iw, ih, -1, tr);
    return;
  }

  if (d->kind == cppsh::ViewKind::Native && d->native_widget) {
    gtk_widget_allocate(d->native_widget, std::max(0, width), std::max(0, height), -1, nullptr);
    return;
  }

  float sx = 0.0f;
  float sy = 0.0f;
  if (d->kind == cppsh::ViewKind::Scroll) {
    bool vp_changed = (width != d->last_alloc_w || height != d->last_alloc_h) && width > 0 && height > 0;
    d->last_alloc_w = width;
    d->last_alloc_h = height;
    cppsh_view_clamp_scroll(self, static_cast<float>(width), static_cast<float>(height));
    sx = d->scroll_offset.x;
    sy = d->scroll_offset.y;
    if (vp_changed && d->event_mask.has(cppsh::EventMask::kScroll) && d->callbacks.on_scroll) {
      d->callbacks.on_scroll(d->node_id,
                             cppsh::ScrollMetrics{sx, sy, static_cast<float>(width),
                                                  static_cast<float>(height)});
    }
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
    if (s.border_radius > 0.0f) {
      GskRoundedRect rr;
      gsk_rounded_rect_init_from_rect(&rr, &rect, s.border_radius);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      gtk_snapshot_append_color(snapshot, &bg, &rect);
      gtk_snapshot_pop(snapshot);
    } else {
      gtk_snapshot_append_color(snapshot, &bg, &rect);
    }
  }

  if (d->kind == cppsh::ViewKind::Image && d->texture && w > 0.0f && h > 0.0f) {
    float tw = static_cast<float>(gdk_texture_get_width(d->texture));
    float th = static_cast<float>(gdk_texture_get_height(d->texture));
    graphene_rect_t dest = rect;
    if (tw > 0.0f && th > 0.0f) {
      switch (d->image_props.resize_mode) {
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

    if (s.border_radius > 0.0f) {
      GskRoundedRect rr;
      gsk_rounded_rect_init_from_rect(&rr, &rect, s.border_radius);
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      gtk_snapshot_append_texture(snapshot, d->texture, &dest);
      gtk_snapshot_pop(snapshot);
    } else {
      gtk_snapshot_push_clip(snapshot, &rect);
      gtk_snapshot_append_texture(snapshot, d->texture, &dest);
      gtk_snapshot_pop(snapshot);
    }
  }

  if (s.border_width > 0.0f && !s.border_color.is_transparent() && w > 0.0f && h > 0.0f) {
    GskRoundedRect rr;
    gsk_rounded_rect_init_from_rect(&rr, &rect, s.border_radius);
    float widths[4] = {s.border_width, s.border_width, s.border_width, s.border_width};
    GdkRGBA bc{s.border_color.r, s.border_color.g, s.border_color.b, s.border_color.a};
    GdkRGBA colors[4] = {bc, bc, bc, bc};
    gtk_snapshot_append_border(snapshot, &rr, widths, colors);
  }

  if (d->kind == cppsh::ViewKind::Text && d->prepared_text && !d->prepared_text->content.empty()) {
    if (!d->cached_layout) {
      cppsh_view_rebuild_layout(self);
    }
    if (d->cached_layout) {
      GdkRGBA fg{0.0f, 0.0f, 0.0f, 1.0f};
      gtk_snapshot_append_layout(snapshot, d->cached_layout, &fg);
    }
  }

  for (GtkWidget* child = gtk_widget_get_first_child(widget); child != nullptr;
       child = gtk_widget_get_next_sibling(child)) {
    gtk_widget_snapshot_child(widget, child, snapshot);
  }

  if (d->kind == cppsh::ViewKind::Scroll && d->scroll_config.shows_indicator && w > 0.0f &&
      h > 0.0f) {
    if (!d->scroll_config.horizontal && d->scroll_content_size.height > h + 1.0f) {
      float ch = d->scroll_content_size.height;
      float thumb_h = std::max(24.0f, (h / ch) * h);
      float track = std::max(1.0f, h - thumb_h);
      float ratio = d->scroll_offset.y / std::max(1.0f, ch - h);
      graphene_rect_t bar{{w - 7.0f, ratio * track + 2.0f}, {5.0f, std::max(4.0f, thumb_h - 4.0f)}};
      GskRoundedRect rr;
      gsk_rounded_rect_init_from_rect(&rr, &bar, 2.5f);
      GdkRGBA bar_color{0.15f, 0.18f, 0.22f, 0.30f};
      gtk_snapshot_push_rounded_clip(snapshot, &rr);
      gtk_snapshot_append_color(snapshot, &bar_color, &bar);
      gtk_snapshot_pop(snapshot);
    } else if (d->scroll_config.horizontal && d->scroll_content_size.width > w + 1.0f) {
      float cw = d->scroll_content_size.width;
      float thumb_w = std::max(24.0f, (w / cw) * w);
      float track = std::max(1.0f, w - thumb_w);
      float ratio = d->scroll_offset.x / std::max(1.0f, cw - w);
      graphene_rect_t bar{{ratio * track + 2.0f, h - 7.0f}, {std::max(4.0f, thumb_w - 4.0f), 5.0f}};
      GskRoundedRect rr;
      gsk_rounded_rect_init_from_rect(&rr, &bar, 2.5f);
      GdkRGBA bar_color{0.15f, 0.18f, 0.22f, 0.30f};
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

static void cppsh_view_dispose(GObject* object) {
  auto* self = CPPSH_VIEW(object);
  if (self->data) {
    self->data->input_widget = nullptr;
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
    if (self->data->cached_layout) {
      g_object_unref(self->data->cached_layout);
      self->data->cached_layout = nullptr;
    }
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

static void on_click_released(GtkGestureClick* /*gesture*/,
                              int /*n_press*/,
                              double x,
                              double y,
                              gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  if (!self->data || !self->data->callbacks.on_press) return;
  int w = gtk_widget_get_width(GTK_WIDGET(self));
  int h = gtk_widget_get_height(GTK_WIDGET(self));
  if (x >= 0.0 && y >= 0.0 && x <= static_cast<double>(w) && y <= static_cast<double>(h)) {
    self->data->callbacks.on_press(self->data->node_id);
  }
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
  // Dismiss only if click fell outside every direct child of the overlay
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

static gboolean on_scroll_event(GtkEventControllerScroll* controller,
                                double dx,
                                double dy,
                                gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->kind != cppsh::ViewKind::Scroll) return FALSE;

  float step = 40.0f;
  GdkScrollUnit unit = gtk_event_controller_scroll_get_unit(controller);
  if (unit == GDK_SCROLL_UNIT_SURFACE) {
    step = 1.0f;
  }

  float w = static_cast<float>(gtk_widget_get_width(GTK_WIDGET(self)));
  float h = static_cast<float>(gtk_widget_get_height(GTK_WIDGET(self)));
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
    gtk_widget_queue_allocate(GTK_WIDGET(self));
    gtk_widget_queue_draw(GTK_WIDGET(self));
    if (d->event_mask.has(cppsh::EventMask::kScroll) && d->callbacks.on_scroll) {
      d->callbacks.on_scroll(
          d->node_id, cppsh::ScrollMetrics{d->scroll_offset.x, d->scroll_offset.y, w, h});
    }
    return TRUE;
  }
  return FALSE;
}

static void on_input_changed(GtkEditable* editable, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d || d->syncing_input) return;
  const char* txt = gtk_editable_get_text(editable);
  std::string s = txt ? txt : "";
  d->input_props.value = s;
  if (d->event_mask.has(cppsh::EventMask::kChangeText) && d->callbacks.on_change_text) {
    d->callbacks.on_change_text(d->node_id, std::move(s));
  }
}

static void on_input_activate(GtkText* text_widget, gpointer user_data) {
  auto* self = CPPSH_VIEW(user_data);
  auto* d = self->data;
  if (!d) return;
  const char* txt = gtk_editable_get_text(GTK_EDITABLE(text_widget));
  std::string s = txt ? txt : "";
  if (d->event_mask.has(cppsh::EventMask::kSubmit) && d->callbacks.on_submit) {
    d->callbacks.on_submit(d->node_id, std::move(s));
  }
}

namespace cppsh::linux_platform {

CppshView* cppsh_view_new(NodeId id, ViewKind kind) {
  auto* self = CPPSH_VIEW(g_object_new(CPPSH_TYPE_VIEW, nullptr));
  self->data->node_id = id;
  self->data->kind = kind;

  if (kind == ViewKind::Scroll) {
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
    GtkEventController* scroll_ctrl = gtk_event_controller_scroll_new(
        static_cast<GtkEventControllerScrollFlags>(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES));
    g_signal_connect(scroll_ctrl, "scroll", G_CALLBACK(on_scroll_event), self);
    gtk_widget_add_controller(GTK_WIDGET(self), scroll_ctrl);
  } else if (kind == ViewKind::Input) {
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
    GtkWidget* entry = gtk_text_new();
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_widget_set_vexpand(entry, TRUE);
    gtk_widget_set_parent(entry, GTK_WIDGET(self));
    g_signal_connect(entry, "changed", G_CALLBACK(on_input_changed), self);
    g_signal_connect(entry, "activate", G_CALLBACK(on_input_activate), self);
    self->data->input_widget = entry;
  } else if (kind == ViewKind::Overlay) {
    GtkGesture* gesture = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), GDK_BUTTON_PRIMARY);
    g_signal_connect(gesture, "released", G_CALLBACK(on_overlay_backdrop_click), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(gesture));
  }

  return self;
}

void cppsh_view_set_frame(CppshView* self, Bounds frame) {
  if (!self || !self->data) return;
  bool width_changed = std::fabs(self->data->frame.width - frame.width) > 0.01f;
  self->data->frame = frame;
  if (width_changed && self->data->kind == ViewKind::Text && self->data->prepared_text) {
    cppsh_view_rebuild_layout(self);
  }
  if (GtkWidget* parent = gtk_widget_get_parent(GTK_WIDGET(self))) {
    gtk_widget_queue_allocate(parent);
  }
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_style(CppshView* self, ViewStyle style) {
  if (!self || !self->data) return;
  self->data->style = style;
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
  cppsh_view_rebuild_layout(self);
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
  cppsh_view_clamp_scroll(self, w, h);
  gtk_widget_queue_allocate(GTK_WIDGET(self));
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_input_props(CppshView* self, InputProps props) {
  if (!self || !self->data || !self->data->input_widget) return;
  auto* d = self->data;
  d->input_props = std::move(props);

  GtkText* text = GTK_TEXT(d->input_widget);
  GtkEditable* editable = GTK_EDITABLE(d->input_widget);

  d->syncing_input = true;
  const char* cur = gtk_editable_get_text(editable);
  if (!cur || std::strcmp(cur, d->input_props.value.c_str()) != 0) {
    gtk_editable_set_text(editable, d->input_props.value.c_str());
  }
  d->syncing_input = false;

  gtk_text_set_placeholder_text(
      text, d->input_props.placeholder.empty() ? nullptr : d->input_props.placeholder.c_str());
  gtk_editable_set_editable(editable, d->input_props.editable ? TRUE : FALSE);
  gtk_text_set_visibility(text, d->input_props.secure_text_entry ? FALSE : TRUE);

  PangoAttrList* attrs = pango_attr_list_new();
  pango_attr_list_insert(
      attrs,
      pango_attr_size_new_absolute(static_cast<int>(
          std::lround(d->input_props.font_size * static_cast<float>(PANGO_SCALE)))));
  pango_attr_list_insert(attrs, pango_attr_weight_new(to_pango_weight(d->input_props.font_weight)));
  pango_attr_list_insert(attrs,
                         pango_attr_foreground_new(to_u16_color(d->input_props.color.r),
                                                   to_u16_color(d->input_props.color.g),
                                                   to_u16_color(d->input_props.color.b)));
  gtk_text_set_attributes(text, attrs);
  pango_attr_list_unref(attrs);

  gtk_widget_queue_allocate(GTK_WIDGET(self));
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void cppsh_view_set_image_props(CppshView* self, ImageProps props) {
  if (!self || !self->data) return;
  auto* d = self->data;
  d->image_props = std::move(props);

  if (d->image_props.source != d->loaded_image_source) {
    if (d->texture) {
      g_object_unref(d->texture);
      d->texture = nullptr;
    }
    d->loaded_image_source = d->image_props.source;
    if (!d->loaded_image_source.empty()) {
      GError* err = nullptr;
      d->texture = gdk_texture_new_from_filename(d->loaded_image_source.c_str(), &err);
      if (err) {
        std::fprintf(stderr,
                     "[cppsh-linux] failed to load image '%s': %s\n",
                     d->loaded_image_source.c_str(),
                     err->message);
        g_error_free(err);
      }
    }
  }
  gtk_widget_queue_draw(GTK_WIDGET(self));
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

  if (mask.has(EventMask::kPress)) {
    if (!d->click_gesture) {
      GtkGesture* gesture = gtk_gesture_click_new();
      gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), GDK_BUTTON_PRIMARY);
      g_signal_connect(gesture, "released", G_CALLBACK(on_click_released), self);
      gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(gesture));
      d->click_gesture = gesture;
    }
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self), "pointer");
  } else {
    if (d->click_gesture) {
      gtk_widget_remove_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(d->click_gesture));
      d->click_gesture = nullptr;
    }
    gtk_widget_set_cursor(GTK_WIDGET(self), nullptr);
  }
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

}  // namespace cppsh::linux_platform
