#pragma once

#include "cppsh/core/text.hpp"

#include <pango/pangocairo.h>

#include <vector>

namespace cppsh::linux_platform {

// Populates a PangoLayout with attributed text spans, font sizes, weights, colors, and wrap width.
// Can be called on either the Engine thread (with its private PangoContext) or the GTK main thread.
void configure_pango_layout(PangoLayout* layout, const AttributedText& text, Points max_width);

// Engine-thread-only TextEngine backed by an isolated PangoCairoFontMap (no shared GTK state).
class PangoTextEngine final : public TextEngine {
 public:
  PangoTextEngine();
  ~PangoTextEngine() override;

  PangoTextEngine(const PangoTextEngine&) = delete;
  PangoTextEngine& operator=(const PangoTextEngine&) = delete;

  [[nodiscard]] Size measure(const AttributedText& text, Points max_width) override;

 private:
  struct CacheEntry {
    AttributedText text;
    Points max_width = 0.0f;
    Size size;
  };

  PangoFontMap* font_map_ = nullptr;
  PangoContext* context_ = nullptr;
  std::vector<CacheEntry> cache_;
};

}  // namespace cppsh::linux_platform
