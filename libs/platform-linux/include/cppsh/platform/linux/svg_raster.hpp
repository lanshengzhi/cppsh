#pragma once

#include "cppsh/core/ops.hpp"

#include <gdk/gdk.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace cppsh::linux_platform {

// Returns true when `source` represents an SVG asset: inline SVG markup,
// `data:image/svg+xml...` URI, or a file path / URI ending in `.svg` / `.svgz`.
[[nodiscard]] bool is_svg_source(std::string_view source) noexcept;

// Builds a deterministic texture cache key incorporating target HiDPI pixel
// dimensions, resize mode, and SVG source content/path.
[[nodiscard]] std::string make_svg_texture_cache_key(std::string_view source,
                                                     float logical_width,
                                                     float logical_height,
                                                     float scale_factor,
                                                     ResizeMode resize_mode);

// Thread-safe off-main-thread SVG decoder and HiDPI rasterizer powered by librsvg + Cairo.
// Returns a newly-owned `GdkTexture*` (caller must `g_object_unref`), or `nullptr` on error.
[[nodiscard]] GdkTexture* rasterize_svg_to_texture(std::string_view source,
                                                   float logical_width,
                                                   float logical_height,
                                                   float scale_factor,
                                                   ResizeMode resize_mode,
                                                   std::string* out_error = nullptr);

// Rasterizes raw in-memory SVG bytes (used by `asset://` Bundle entries).
[[nodiscard]] GdkTexture* rasterize_svg_bytes_to_texture(std::span<const uint8_t> svg_bytes,
                                                         float logical_width,
                                                         float logical_height,
                                                         float scale_factor,
                                                         ResizeMode resize_mode,
                                                         std::string* out_error = nullptr);

}  // namespace cppsh::linux_platform
