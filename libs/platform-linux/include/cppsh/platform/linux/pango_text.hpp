#pragma once

#include "cppsh/core/text.hpp"

#include <pango/pangocairo.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cppsh::linux_platform {

// Writes font bytes into a Linux memfd (short hashed name, EINTR-safe). Returns fd or -1.
int write_memfd_font(std::string_view name, std::span<const uint8_t> bytes);

// Registers all font files into one FcConfig on an isolated PangoFcFontMap (single config swap).
bool register_font_files_on_pango_map(PangoFontMap* map, const std::vector<std::string>& paths);

// Writes (name, bytes) fonts into memfds and registers them in a single FcConfig swap.
// On success appends the owned memfds to `out_fds`; on failure closes all created fds.
bool register_font_bytes_on_pango_map(
    PangoFontMap* map,
    const std::vector<std::pair<std::string, std::span<const uint8_t>>>& fonts,
    std::vector<int>& out_fds);

// Populates a PangoLayout with attributed text spans, font sizes, weights, line heights,
// colors (optional), and wrap width.
void configure_pango_layout(PangoLayout* layout,
                            const AttributedText& text,
                            Points max_width,
                            bool include_colors = true);

// Engine-thread-only TextEngine backed by an isolated PangoCairoFontMap (no shared GTK state).
// Shapes text ONCE into plain GlyphRun data for zero-layout GskTextNode main-thread rendering.
class PangoTextEngine final : public TextEngine {
 public:
  PangoTextEngine();
  ~PangoTextEngine() override;

  PangoTextEngine(const PangoTextEngine&) = delete;
  PangoTextEngine& operator=(const PangoTextEngine&) = delete;

  [[nodiscard]] Size measure(const AttributedText& text, Points max_width) override;
  [[nodiscard]] std::shared_ptr<const PreparedText> layout(
      const AttributedText& text,
      Points width,
      Points height,
      bool include_selection_geometry = false) override;
  [[nodiscard]] std::shared_ptr<const PreparedText> layout_with_metrics(
      const AttributedText& text,
      Points width,
      Points height) override;
  void set_scale_factor(float scale) override;

  // Registers application-private fonts from a Bundle into this Engine's font map in one batch.
  // Backed by Linux memfds kept alive for the lifetime of the engine.
  bool register_fonts(
      const std::vector<std::pair<std::string, std::span<const uint8_t>>>& fonts);

 private:
  struct MeasureKey {
    uint64_t metric_hash = 0;
    int32_t width_q = 0;  // quantized width in 1/100 pt

    bool operator==(const MeasureKey&) const = default;
  };

  struct MeasureKeyHash {
    size_t operator()(const MeasureKey& k) const noexcept {
      return static_cast<size_t>(
          k.metric_hash ^ (static_cast<uint64_t>(k.width_q) * 0x9e3779b97f4a7c15ULL));
    }
  };

  struct MeasureEntry {
    AttributedText text;
    Size size;
  };

  struct ShapedEntry {
    std::shared_ptr<const PreparedText> prepared;
  };

  struct FontDescEntry {
    std::string family;
    int32_t size_pu = 0;
    FontWeight weight = FontWeight::Normal;
    FontStyle style = FontStyle::Normal;
    PangoFontDescription* desc = nullptr;
  };

  struct FontMetricsInfo {
    Points underline_offset = 2.0f;
    Points underline_thickness = 1.0f;
    Points strikethrough_offset = -5.0f;
    Points strikethrough_thickness = 1.0f;
  };

  struct FontInfo {
    std::string desc;
    FontMetricsInfo metrics;
  };

  static constexpr size_t kLayoutRingSize = 64;

  struct LayoutSlot {
    PangoLayout* layout = nullptr;
    MeasureKey key{0, -1};
    bool valid = false;
    bool has_clamping = false;
    bool has_attrs = false;
    bool wrap_initialized = false;
    const PangoFontDescription* last_font_desc = nullptr;
    TextAlign last_align = TextAlign::Left;
    int last_width_pu = -1;
    AttributedText text;
    Size size{};
  };

  static uint64_t hash_text_metrics(const AttributedText& text) noexcept;
  PangoFontDescription* get_font_desc(const TextStyle& style);
  void configure_fast(LayoutSlot& slot, const AttributedText& text, Points max_width);
  const FontInfo& get_font_info_cached(PangoFont* font);
  std::vector<GlyphRun> extract_glyph_runs(PangoLayout* layout,
                                           const AttributedText& text,
                                           bool include_selection_geometry,
                                           std::vector<TextLine>& out_lines,
                                           std::vector<TextCluster>& out_clusters,
                                           uint32_t& out_text_byte_len,
                                           uint32_t& out_line_count,
                                           bool& out_truncated);
  static std::vector<TextLineMetrics> extract_line_metrics(PangoLayout* layout,
                                                           const AttributedText& text);
  std::shared_ptr<const PreparedText> layout_internal(const AttributedText& text,
                                                      Points width,
                                                      Points height,
                                                      bool include_selection_geometry,
                                                      bool include_line_metrics);

  PangoFontMap* font_map_ = nullptr;
  PangoContext* context_ = nullptr;
  std::vector<int> app_font_fds_;

  std::array<LayoutSlot, kLayoutRingSize> layout_ring_{};
  size_t ring_cursor_ = 0;

  std::vector<FontDescEntry> font_desc_objs_;
  std::unordered_map<MeasureKey, MeasureEntry, MeasureKeyHash> measure_cache_;
  std::unordered_map<MeasureKey, ShapedEntry, MeasureKeyHash> shaped_cache_;
  std::unordered_map<PangoFont*, FontInfo> font_info_cache_;
  PangoFont* last_font_ = nullptr;
  const FontInfo* last_font_info_ = nullptr;
};

}  // namespace cppsh::linux_platform
