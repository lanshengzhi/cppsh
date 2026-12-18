#pragma once

#include "cppsh/core/animation.hpp"
#include "cppsh/core/extension.hpp"
#include "cppsh/core/mount.hpp"
#include "cppsh/core/types.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

G_BEGIN_DECLS

#define CPPSH_TYPE_VIEW (cppsh_view_get_type())
G_DECLARE_FINAL_TYPE(CppshView, cppsh_view, CPPSH, VIEW, GtkWidget)

G_END_DECLS

namespace cppsh {
class Bundle;
}

namespace cppsh::linux_platform {

struct ViewEventCallbacks {
  std::function<void(NodeId)> on_press;
  std::function<void(NodeId, Points, Points)> on_span_press;
  std::function<void(NodeId, Points, Points, bool)> on_span_hover;
  std::function<void(NodeId, std::string)> on_change_text;
  std::function<void(NodeId, std::string)> on_submit;
  std::function<void(NodeId, ScrollMetrics)> on_scroll;
  std::function<void(NodeId)> on_dismiss;
  std::function<void(NodeId)> on_hover_in;
  std::function<void(NodeId)> on_hover_out;
  std::function<void(NodeId, bool)> on_native_hover;
  std::function<void(NodeId, bool)> on_native_active;
  std::function<void(NodeId)> on_focus;
  std::function<void(NodeId)> on_blur;
  std::function<void(NodeId, PointerEvent)> on_pointer_down;
  std::function<void(NodeId, PointerEvent)> on_pointer_move;
  std::function<void(NodeId, PointerEvent)> on_pointer_up;
  std::function<void(NodeId, ContextMenuEvent)> on_context_menu;
  std::function<void(NodeId, FileDropEvent)> on_file_drop;
};

struct InputEventCallbacks {
  std::function<void(NodeId, Points, Points)> on_scroll;
  std::function<void(NodeId, std::string, uint32_t)> on_ime_preedit;
  std::function<void(NodeId, std::string)> on_ime_commit;
};

// Tracks multi-click cadence (1, 2, 3) using GTK's double-click time & distance settings.
struct ClickTracker {
  guint32 last_press_time = 0;
  Points last_x = 0.0f;
  Points last_y = 0.0f;
  int32_t click_count = 0;

  [[nodiscard]] int32_t record_press(guint32 event_time, Points x, Points y) noexcept;
};

// Shared GDK surface->root/target coordinate transform + PointerEvent builder.
[[nodiscard]] bool gdk_event_to_pointer_event(GdkEvent* event,
                                              GtkWidget* root_widget,
                                              GtkWidget* target_widget,
                                              int32_t pointer_id,
                                              PointerEvent& out);
[[nodiscard]] GtkWidget* cppsh_view_find_surface_root(GtkWidget* widget);

// Per-Surface main-thread cache for PangoFont and decoded GdkTexture objects.
// Owned by CppshSurface::State (eliminates cross-Surface global mutable singletons).
class SurfaceRenderCache {
 public:
  SurfaceRenderCache() = default;
  ~SurfaceRenderCache();

  // Optional application Bundle for resolving `asset://` image and icon sources.
  std::shared_ptr<const cppsh::Bundle> bundle;

  // Main-thread-owned isolated PangoContext for resolving bundled fonts (borrowed ref).
  PangoContext* font_context = nullptr;

  SurfaceRenderCache(const SurfaceRenderCache&) = delete;
  SurfaceRenderCache& operator=(const SurfaceRenderCache&) = delete;

  // Loads or retrieves a cached PangoFont for `desc_str` (borrowed ref owned by cache).
  PangoFont* get_font(PangoContext* ctx, const std::string& desc_str);

  // Retrieves a new ref to a cached GdkTexture (caller must g_object_unref), or nullptr.
  GdkTexture* get_texture(const std::string& key);

  // Inserts or replaces a cached GdkTexture (cache takes its own ref).
  void put_texture(const std::string& key, GdkTexture* tex);

  // Releases all cached fonts and textures immediately.
  void clear();

  [[nodiscard]] size_t font_count() const noexcept { return fonts_.size(); }
  [[nodiscard]] size_t texture_count() const noexcept { return textures_.size(); }

  // Per-surface warm tooltip grace timestamp (monotonic microseconds).
  gint64 last_tooltip_hide_us = 0;

 private:
  std::unordered_map<std::string, PangoFont*> fonts_;
  std::unordered_map<std::string, GdkTexture*> textures_;
};

CppshView* cppsh_view_new(NodeId id,
                          ViewKind kind,
                          std::shared_ptr<SurfaceRenderCache> render_cache = nullptr);

void cppsh_view_set_frame(CppshView* self, Bounds frame);
void cppsh_view_set_style(CppshView* self, ViewStyle style);
void cppsh_view_set_anim_transform(CppshView* self, AnimTransform transform);
void cppsh_view_set_text_layout(CppshView* self, std::shared_ptr<const PreparedText> layout);
void cppsh_view_set_text_selectable(CppshView* self, bool selectable);
void cppsh_view_set_text_selection(CppshView* self, std::vector<Bounds> rects, Color color);
void cppsh_view_set_scroll_config(CppshView* self, ScrollConfig config);
void cppsh_view_set_scroll_content_size(CppshView* self, Size content_size);
void cppsh_view_set_scroll_offset(CppshView* self, Point offset, bool animated = false);
void cppsh_view_set_input_props(CppshView* self, InputProps props);
void cppsh_view_set_input_state(CppshView* self, InputRenderState state);
void cppsh_view_set_input_callbacks(CppshView* self, InputEventCallbacks callbacks);
// Filters a GTK key press through GtkIMMulticontext for a focused Input view.
// Returns true if the caller should dispatch `out_key_override` (if non-empty) or the normal KeyEvent to Engine.
// Returns false if the IME consumed the key (e.g. active CJK composition).
bool cppsh_view_filter_input_key(CppshView* self,
                                 GdkEvent* event,
                                 guint keyval,
                                 GdkModifierType mods,
                                 std::string& out_committed_text);
void cppsh_view_set_image_props(CppshView* self, ImageProps props);
void cppsh_view_set_icon_props(CppshView* self, IconProps props);
void cppsh_view_set_scale_factor(CppshView* self, float scale_factor);
void cppsh_view_set_overlay_props(CppshView* self, OverlayProps props);
void cppsh_view_attach_native_widget(
    CppshView* self,
    GtkWidget* native_widget,
    std::function<void(const std::unordered_map<std::string, NativeValue>&)> on_props);
void cppsh_view_update_native_props(CppshView* self,
                                    const std::unordered_map<std::string, NativeValue>& props);
void cppsh_view_set_event_mask(CppshView* self, EventMask mask, ViewEventCallbacks callbacks);
void cppsh_view_set_tooltip(CppshView* self, std::optional<TooltipConfig> tooltip);
void cppsh_view_set_layout_animation(CppshView* self, LayoutAnimationConfig config);
void cppsh_view_set_focus_callbacks(CppshView* self,
                                    std::function<void(NodeId)> on_focus,
                                    std::function<void(NodeId)> on_blur);
void cppsh_view_grab_focus(CppshView* self);
void cppsh_view_restart_caret_blink(CppshView* self);
void cppsh_view_set_resize_callback(CppshView* self, std::function<void(Size)> on_resize);

[[nodiscard]] NodeId cppsh_view_get_node_id(CppshView* self);
[[nodiscard]] ViewKind cppsh_view_get_kind(CppshView* self);
[[nodiscard]] bool cppsh_view_has_native_widget(CppshView* self);
[[nodiscard]] bool cppsh_view_is_modal_overlay(CppshView* self) noexcept;
[[nodiscard]] bool cppsh_view_dismisses_on_outside_press(CppshView* self) noexcept;
[[nodiscard]] bool cppsh_view_is_text_selectable(CppshView* self) noexcept;
[[nodiscard]] bool cppsh_view_has_pointer_down_handler(CppshView* self) noexcept;
[[nodiscard]] const char* cppsh_cursor_to_gtk_name(Cursor cursor) noexcept;
[[nodiscard]] const char* cppsh_view_get_effective_cursor_name(CppshView* self) noexcept;
void cppsh_view_set_cursor_override(CppshView* self, const char* cursor_name);

}  // namespace cppsh::linux_platform
