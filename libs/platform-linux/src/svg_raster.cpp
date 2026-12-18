#include "cppsh/platform/linux/svg_raster.hpp"

#include <cairo/cairo.h>
#include <librsvg/rsvg.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace cppsh::linux_platform {

GdkTexture* rasterize_svg_handle_to_texture(RsvgHandle* handle,
                                            float logical_width,
                                            float logical_height,
                                            float scale_factor,
                                            ResizeMode resize_mode,
                                            std::string* out_error);

namespace {

constexpr int kMaxRasterDimension = 4096;

inline char ascii_lower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool starts_with_ci(std::string_view s, std::string_view prefix) noexcept {
  if (s.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (ascii_lower(s[i]) != ascii_lower(prefix[i])) return false;
  }
  return true;
}

bool ends_with_ci(std::string_view s, std::string_view suffix) noexcept {
  if (s.size() < suffix.size()) return false;
  size_t off = s.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    if (ascii_lower(s[off + i]) != ascii_lower(suffix[i])) return false;
  }
  return true;
}

bool contains_ci(std::string_view haystack, std::string_view needle) noexcept {
  if (needle.empty()) return true;
  if (haystack.size() < needle.size()) return false;
  for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    if (starts_with_ci(haystack.substr(i), needle)) return true;
  }
  return false;
}

std::string_view trim_leading_ws(std::string_view s) noexcept {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
    s.remove_prefix(1);
  }
  return s;
}

int hex_digit(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

std::string percent_decode(std::string_view in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '%' && i + 2 < in.size()) {
      int hi = hex_digit(in[i + 1]);
      int lo = hex_digit(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

float normalize_scale(float scale_factor) noexcept {
  if (!std::isfinite(scale_factor) || scale_factor <= 0.0f) return 1.0f;
  return std::clamp(scale_factor, 0.25f, 8.0f);
}

RsvgHandle* load_rsvg_handle(std::string_view source, std::string* out_error) {
  std::string_view trimmed = trim_leading_ws(source);
  if (trimmed.empty()) {
    if (out_error) *out_error = "empty SVG source";
    return nullptr;
  }

  GError* err = nullptr;
  RsvgHandle* handle = nullptr;

  if (starts_with_ci(trimmed, "<svg") || starts_with_ci(trimmed, "<?xml")) {
    handle = rsvg_handle_new_from_data(
        reinterpret_cast<const guint8*>(trimmed.data()), trimmed.size(), &err);
  } else if (starts_with_ci(trimmed, "data:image/svg+xml")) {
    size_t comma = trimmed.find(',');
    if (comma == std::string_view::npos) {
      if (out_error) *out_error = "malformed SVG data URI: missing comma";
      return nullptr;
    }
    std::string_view meta = trimmed.substr(0, comma);
    std::string_view payload = trimmed.substr(comma + 1);
    if (contains_ci(meta, ";base64")) {
      std::string b64(payload);
      gsize decoded_len = 0;
      guchar* decoded = g_base64_decode(b64.c_str(), &decoded_len);
      if (!decoded || decoded_len == 0) {
        if (decoded) g_free(decoded);
        if (out_error) *out_error = "invalid base64 payload in SVG data URI";
        return nullptr;
      }
      handle = rsvg_handle_new_from_data(decoded, decoded_len, &err);
      g_free(decoded);
    } else {
      std::string decoded = percent_decode(payload);
      handle = rsvg_handle_new_from_data(
          reinterpret_cast<const guint8*>(decoded.data()), decoded.size(), &err);
    }
  } else if (starts_with_ci(trimmed, "file://")) {
    size_t cut = trimmed.find_first_of("?#");
    std::string uri_str(cut == std::string_view::npos ? trimmed : trimmed.substr(0, cut));
    char* filename = g_filename_from_uri(uri_str.c_str(), nullptr, &err);
    if (!filename) {
      if (out_error) *out_error = err ? err->message : "invalid file:// URI";
      if (err) g_error_free(err);
      return nullptr;
    }
    handle = rsvg_handle_new_from_file(filename, &err);
    g_free(filename);
  } else {
    size_t cut = trimmed.find_first_of("?#");
    std::string path_str(cut == std::string_view::npos ? trimmed : trimmed.substr(0, cut));
    handle = rsvg_handle_new_from_file(path_str.c_str(), &err);
  }

  if (!handle) {
    if (out_error) *out_error = err ? err->message : "failed to parse SVG";
    if (err) g_error_free(err);
    return nullptr;
  }
  return handle;
}

}  // namespace

bool is_svg_source(std::string_view source) noexcept {
  std::string_view trimmed = trim_leading_ws(source);
  if (trimmed.empty()) return false;
  if (starts_with_ci(trimmed, "<svg")) return true;
  if (starts_with_ci(trimmed, "<?xml") && contains_ci(trimmed, "<svg")) return true;
  if (starts_with_ci(trimmed, "data:image/svg+xml")) return true;
  if (starts_with_ci(trimmed, "data:")) return false;

  size_t cut = trimmed.find_first_of("?#");
  std::string_view path_part = (cut == std::string_view::npos) ? trimmed : trimmed.substr(0, cut);
  return ends_with_ci(path_part, ".svg") || ends_with_ci(path_part, ".svgz");
}

std::string make_svg_texture_cache_key(std::string_view source,
                                       float logical_width,
                                       float logical_height,
                                       float scale_factor,
                                       ResizeMode resize_mode) {
  float scale = normalize_scale(scale_factor);
  int pw = 0;
  int ph = 0;
  if (std::isfinite(logical_width) && logical_width > 0.0f && std::isfinite(logical_height) &&
      logical_height > 0.0f) {
    pw = std::clamp(static_cast<int>(std::ceil(logical_width * scale)), 1, kMaxRasterDimension);
    ph = std::clamp(static_cast<int>(std::ceil(logical_height * scale)), 1, kMaxRasterDimension);
  }
  int scale_q = static_cast<int>(std::lround(scale * 100.0f));
  std::string key;
  key.reserve(48 + source.size());
  key += "svg:";
  key += std::to_string(pw);
  key += 'x';
  key += std::to_string(ph);
  key += '@';
  key += std::to_string(scale_q);
  key += ':';
  key += std::to_string(static_cast<int>(resize_mode));
  key += ':';
  key.append(source.data(), source.size());
  return key;
}

GdkTexture* rasterize_svg_to_texture(std::string_view source,
                                     float logical_width,
                                     float logical_height,
                                     float scale_factor,
                                     ResizeMode resize_mode,
                                     std::string* out_error) {
  RsvgHandle* handle = load_rsvg_handle(source, out_error);
  if (!handle) return nullptr;
  return rasterize_svg_handle_to_texture(handle, logical_width, logical_height, scale_factor,
                                         resize_mode, out_error);
}

GdkTexture* rasterize_svg_bytes_to_texture(std::span<const uint8_t> svg_bytes,
                                           float logical_width,
                                           float logical_height,
                                           float scale_factor,
                                           ResizeMode resize_mode,
                                           std::string* out_error) {
  GError* err = nullptr;
  RsvgHandle* handle = rsvg_handle_new_from_data(svg_bytes.data(), svg_bytes.size(), &err);
  if (!handle) {
    if (out_error) *out_error = err ? err->message : "failed to parse bundled SVG";
    if (err) g_error_free(err);
    return nullptr;
  }
  return rasterize_svg_handle_to_texture(handle, logical_width, logical_height, scale_factor,
                                         resize_mode, out_error);
}

GdkTexture* rasterize_svg_handle_to_texture(RsvgHandle* handle,
                                            float logical_width,
                                            float logical_height,
                                            float scale_factor,
                                            ResizeMode resize_mode,
                                            std::string* out_error) {

  double iw = 0.0;
  double ih = 0.0;
  if (!rsvg_handle_get_intrinsic_size_in_pixels(handle, &iw, &ih) || iw <= 0.0 || ih <= 0.0) {
    gboolean has_w = FALSE;
    gboolean has_h = FALSE;
    gboolean has_vb = FALSE;
    RsvgLength w_len{};
    RsvgLength h_len{};
    RsvgRectangle vb{};
    rsvg_handle_get_intrinsic_dimensions(handle, &has_w, &w_len, &has_h, &h_len, &has_vb, &vb);
    if (has_vb && vb.width > 0.0 && vb.height > 0.0) {
      iw = vb.width;
      ih = vb.height;
    } else if (has_w && w_len.length > 0.0 && has_h && h_len.length > 0.0) {
      iw = w_len.length;
      ih = h_len.length;
    } else {
      iw = (std::isfinite(logical_width) && logical_width > 0.0f)
               ? static_cast<double>(logical_width)
               : 24.0;
      ih = (std::isfinite(logical_height) && logical_height > 0.0f)
               ? static_cast<double>(logical_height)
               : 24.0;
    }
  }

  float scale = normalize_scale(scale_factor);
  double draw_w = iw;
  double draw_h = ih;
  bool has_target = (std::isfinite(logical_width) && logical_width > 0.0f &&
                     std::isfinite(logical_height) && logical_height > 0.0f);
  if (has_target) {
    double lw = static_cast<double>(logical_width);
    double lh = static_cast<double>(logical_height);
    switch (resize_mode) {
      case ResizeMode::Contain: {
        double s = std::min(lw / iw, lh / ih);
        draw_w = iw * s;
        draw_h = ih * s;
        break;
      }
      case ResizeMode::Cover: {
        double s = std::max(lw / iw, lh / ih);
        draw_w = iw * s;
        draw_h = ih * s;
        break;
      }
      case ResizeMode::Stretch:
        draw_w = lw;
        draw_h = lh;
        break;
      case ResizeMode::Center:
        draw_w = iw;
        draw_h = ih;
        break;
    }
  }

  int pw = std::clamp(static_cast<int>(std::ceil(draw_w * scale)), 1, kMaxRasterDimension);
  int ph = std::clamp(static_cast<int>(std::ceil(draw_h * scale)), 1, kMaxRasterDimension);

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
  if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
    if (out_error) *out_error = "failed to allocate Cairo image surface for SVG";
    cairo_surface_destroy(surface);
    g_object_unref(handle);
    return nullptr;
  }

  cairo_t* cr = cairo_create(surface);
  GError* err = nullptr;
  gboolean ok = FALSE;
  if (resize_mode == ResizeMode::Stretch && has_target && iw > 0.0 && ih > 0.0) {
    cairo_scale(cr, static_cast<double>(pw) / iw, static_cast<double>(ph) / ih);
    RsvgRectangle vp{0.0, 0.0, iw, ih};
    ok = rsvg_handle_render_document(handle, cr, &vp, &err);
  } else {
    RsvgRectangle vp{0.0, 0.0, static_cast<double>(pw), static_cast<double>(ph)};
    ok = rsvg_handle_render_document(handle, cr, &vp, &err);
  }

  cairo_surface_flush(surface);
  cairo_destroy(cr);
  g_object_unref(handle);

  if (!ok) {
    if (out_error) *out_error = err ? err->message : "rsvg_handle_render_document failed";
    if (err) g_error_free(err);
    cairo_surface_destroy(surface);
    return nullptr;
  }

  int stride = cairo_image_surface_get_stride(surface);
  unsigned char* data = cairo_image_surface_get_data(surface);
  GBytes* bytes = g_bytes_new(data, static_cast<gsize>(stride) * static_cast<gsize>(ph));
  cairo_surface_destroy(surface);

#if G_BYTE_ORDER == G_LITTLE_ENDIAN
  constexpr GdkMemoryFormat kFmt = GDK_MEMORY_B8G8R8A8_PREMULTIPLIED;
#else
  constexpr GdkMemoryFormat kFmt = GDK_MEMORY_A8R8G8B8_PREMULTIPLIED;
#endif
  GdkTexture* tex = gdk_memory_texture_new(pw, ph, kFmt, bytes, static_cast<gsize>(stride));
  g_bytes_unref(bytes);
  return tex;
}

}  // namespace cppsh::linux_platform
