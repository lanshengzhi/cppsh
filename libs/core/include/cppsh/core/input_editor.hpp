#pragma once

#include "cppsh/core/mount.hpp"
#include "cppsh/core/ops.hpp"
#include "cppsh/core/text.hpp"
#include "cppsh/core/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cppsh {

struct InputEditResult {
  bool handled = false;
  bool text_changed = false;
  bool visual_changed = false;
  bool submitted = false;
  bool request_paste = false;
  std::optional<std::string> clipboard_write;
};

// Engine-thread text editing state machine for single-line and multiline <Input>.
class InputEditor {
 public:
  [[nodiscard]] const std::string& text() const noexcept { return text_; }
  [[nodiscard]] uint32_t caret() const noexcept { return caret_; }
  [[nodiscard]] uint32_t selection_anchor() const noexcept { return selection_anchor_; }
  [[nodiscard]] bool has_selection() const noexcept { return selection_anchor_ != caret_; }
  [[nodiscard]] std::pair<uint32_t, uint32_t> selection_range() const noexcept {
    return (selection_anchor_ <= caret_) ? std::make_pair(selection_anchor_, caret_)
                                         : std::make_pair(caret_, selection_anchor_);
  }
  [[nodiscard]] std::pair<uint32_t, uint32_t> selection_utf16() const noexcept;
  bool set_selection_utf16(uint32_t start_utf16, uint32_t end_utf16) noexcept;
  [[nodiscard]] const std::string& preedit() const noexcept { return preedit_; }
  [[nodiscard]] uint32_t preedit_cursor() const noexcept { return preedit_cursor_; }
  [[nodiscard]] Point scroll_offset() const noexcept { return scroll_offset_; }
  [[nodiscard]] bool caret_affinity_upstream() const noexcept { return caret_affinity_upstream_; }
  [[nodiscard]] bool dragging() const noexcept { return dragging_; }

  // Synchronizes text from external JS `value` prop.
  // Returns true if text actually changed (controlled echo with identical text preserves caret/undo).
  bool sync_external_value(std::string_view value);

  // Scroll adjustment (delta in points); clamps to [0, max_scroll].
  bool scroll_by(Points dx, Points dy, bool multiline, Size content_size, Size inner_size);
  void clamp_scroll(bool multiline, Size content_size, Size inner_size) noexcept;
  void ensure_caret_visible(bool multiline,
                            const Bounds& caret_rect,
                            Size content_size,
                            Size inner_size) noexcept;

  // Builds display AttributedText (value, value+preedit, masked bullets, or placeholder).
  [[nodiscard]] AttributedText build_display_text(const InputProps& props,
                                                  bool& out_showing_placeholder) const;

  // Maps logical UTF-8 byte offset in `text_` to byte offset in the displayed text
  // (accounting for secureTextEntry bullet masking and active IME preedit).
  [[nodiscard]] uint32_t logical_to_display_byte(uint32_t logical_byte,
                                                 const InputProps& props,
                                                 bool include_preedit_cursor = false) const noexcept;
  [[nodiscard]] uint32_t display_to_logical_byte(uint32_t display_byte,
                                                 const InputProps& props) const noexcept;

  // Key, paste, pointer, and IME operations (expanded across TDD slices).
  InputEditResult handle_key_down(const KeyEvent& ev,
                                  const InputProps& props,
                                  const PreparedText* layout,
                                  Size inner_size);
  InputEditResult insert_text(std::string_view raw_text, const InputProps& props);
  InputEditResult insert_text_at(std::string_view raw_text,
                                 const InputProps& props,
                                 std::optional<uint32_t> replace_start_utf16,
                                 std::optional<uint32_t> replace_end_utf16);
  bool set_preedit(std::string_view preedit, uint32_t cursor_bytes);
  InputEditResult commit_ime(std::string_view text, const InputProps& props);
  bool handle_pointer_down(Points content_x,
                           Points content_y,
                           bool shift,
                           int click_count,
                           const InputProps& props,
                           const PreparedText* layout);
  bool handle_pointer_move(Points content_x,
                           Points content_y,
                           const InputProps& props,
                           const PreparedText* layout);
  void handle_pointer_up() noexcept { dragging_ = false; }

  // UTF-8, UTF-16 & word boundary utilities.
  [[nodiscard]] static uint32_t utf8_to_utf16(std::string_view s, uint32_t byte_pos) noexcept;
  [[nodiscard]] static uint32_t utf16_to_utf8(std::string_view s, uint32_t utf16_pos) noexcept;
  [[nodiscard]] static uint32_t clamp_utf8(std::string_view s, uint32_t pos) noexcept;
  [[nodiscard]] static uint32_t prev_utf8(std::string_view s, uint32_t pos) noexcept;
  [[nodiscard]] static uint32_t next_utf8(std::string_view s, uint32_t pos) noexcept;
  [[nodiscard]] static uint32_t prev_word(std::string_view s, uint32_t pos) noexcept;
  [[nodiscard]] static uint32_t next_word(std::string_view s, uint32_t pos) noexcept;
  [[nodiscard]] static std::pair<uint32_t, uint32_t> word_range_at(std::string_view s,
                                                                   uint32_t pos) noexcept;
  [[nodiscard]] static std::pair<uint32_t, uint32_t> paragraph_range_at(std::string_view s,
                                                                        uint32_t pos) noexcept;

 private:
  struct UndoEntry {
    std::string text;
    uint32_t caret = 0;
    uint32_t anchor = 0;
  };

  static constexpr size_t kMaxUndoEntries = 256;

  void push_undo();
  bool delete_selection_no_undo();

  std::string text_;
  uint32_t caret_ = 0;
  uint32_t selection_anchor_ = 0;
  bool caret_affinity_upstream_ = false;
  std::optional<Points> preferred_x_;

  std::string preedit_;
  uint32_t preedit_cursor_ = 0;

  Point scroll_offset_{0.0f, 0.0f};
  bool dragging_ = false;

  std::vector<UndoEntry> undo_stack_;
  std::vector<UndoEntry> redo_stack_;
};

}  // namespace cppsh
