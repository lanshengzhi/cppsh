#pragma once

#include "cppsh/core/text.hpp"

#include <pango/pangocairo.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace cppsh::linux_platform {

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
  [[nodiscard]] std::shared_ptr<const PreparedText> layout(const AttributedText& text,
                                                           Points width,
                                                           Points height) override;
  [[nodiscard]] std::shared_ptr<const PreparedText> layout_with_metrics(
      const AttributedText& text,
      Points width,
      Points height) override;
  void set_scale_factor(float scale) override;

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
    AttributedText text;
    Size size;
    std::vector<GlyphRun> runs;
    std::vector<TextLine> lines;
    std::vector<TextCluster> clusters;
    std::vector<TextLineMetrics> line_metrics;
    uint32_t text_byte_len = 0;
    uint32_t line_count = 0;
    bool is_truncated = false;
    bool has_line_metrics = false;
  };

  struct FontDescKey {
    std::string family;
    int32_t size_pu = 0;
    FontWeight weight = FontWeight::Normal;
    FontStyle style = FontStyle::Normal;

    bool operator==(const FontDescKey&) const = default;
  };

  struct FontDescKeyHash {
    size_t operator()(const FontDescKey& k) const noexcept {
      size_t h = std::hash<std::string>{}(k.family);
      h ^= static_cast<size_t>(k.size_pu) * 0x9e3779b97f4a7c15ULL;
      h ^= static_cast<size_t>(k.weight) << 1;
      h ^= static_cast<size_t>(k.style) << 17;
      return h;
    }
  };

  struct FontMetricsInfo {
    Points underline_offset = 2.0f;
    Points underline_thickness = 1.0f;
    Points strikethrough_offset = -5.0f;
    Points strikethrough_thickness = 1.0f;
  };

  static constexpr size_t kLayoutRingSize = 64;

  struct LayoutSlot {
    PangoLayout* layout = nullptr;
    MeasureKey key{0, -1};
    bool valid = false;
    AttributedText text;
    Size size{};
  };

  static uint64_t hash_text_metrics(const AttributedText& text) noexcept;
  PangoFontDescription* get_font_desc(const TextStyle& style);
  void configure_fast(PangoLayout* layout, const AttributedText& text, Points max_width);
  const std::string& describe_font_cached(PangoFont* font);
  const FontMetricsInfo& get_font_metrics_cached(PangoFont* font);
  std::vector<GlyphRun> extract_glyph_runs(PangoLayout* layout,
                                           const AttributedText& text,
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
                                                      bool include_line_metrics);

  PangoFontMap* font_map_ = nullptr;
  PangoContext* context_ = nullptr;

  std::array<LayoutSlot, kLayoutRingSize> layout_ring_{};
  size_t ring_cursor_ = 0;

  std::unordered_map<FontDescKey, PangoFontDescription*, FontDescKeyHash> font_desc_objs_;
  std::unordered_map<MeasureKey, MeasureEntry, MeasureKeyHash> measure_cache_;
  std::unordered_map<MeasureKey, ShapedEntry, MeasureKeyHash> shaped_cache_;
  std::unordered_map<PangoFont*, std::string> font_desc_cache_;
  std::unordered_map<PangoFont*, FontMetricsInfo> font_metrics_cache_;
};

}  // namespace cppsh::linux_platform
