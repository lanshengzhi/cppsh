#include "cppsh/core/input_editor.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace cppsh {

namespace {

inline bool is_utf8_cont(unsigned char b) noexcept {
  return (b & 0xC0) == 0x80;
}

enum class CharClass : uint8_t {
  Space = 0,
  Word = 1,
  Punct = 2,
};

CharClass classify_at(std::string_view s, uint32_t pos) noexcept {
  if (pos >= s.size()) return CharClass::Space;
  auto b = static_cast<unsigned char>(s[pos]);
  if (b < 0x80) {
    if (std::isspace(b)) return CharClass::Space;
    if (std::isalnum(b) || b == '_') return CharClass::Word;
    return CharClass::Punct;
  }
  return CharClass::Word;
}

bool is_printable_utf8_key(std::string_view key) noexcept {
  if (key.empty()) return false;
  // Reject named non-printable keys (ASCII length > 1 like "Enter", "ArrowLeft", "Shift_L")
  auto b0 = static_cast<unsigned char>(key[0]);
  if (b0 < 0x80) {
    return key.size() == 1 && b0 >= 0x20 && b0 != 0x7F;
  }
  // Multi-byte UTF-8 sequence(s) (printable non-ASCII characters or IME commit strings)
  for (unsigned char c : key) {
    if (c < 0x20 || c == 0x7F) return false;
  }
  return true;
}

std::string sanitize_insert_text(std::string_view raw, bool multiline) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    char c = raw[i];
    if (c == '\r') {
      if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
      if (multiline) {
        out.push_back('\n');
      } else {
        out.push_back(' ');
      }
    } else if (c == '\n') {
      if (multiline) {
        out.push_back('\n');
      } else {
        out.push_back(' ');
      }
    } else {
      out.push_back(c);
    }
  }
  return out;
}

}  // namespace

uint32_t InputEditor::utf8_to_utf16(std::string_view s, uint32_t byte_pos) noexcept {
  uint32_t limit = std::min<uint32_t>(clamp_utf8(s, byte_pos), static_cast<uint32_t>(s.size()));
  uint32_t u16 = 0;
  uint32_t i = 0;
  while (i < limit) {
    unsigned char b = static_cast<unsigned char>(s[i]);
    if (b < 0x80) {
      ++i;
      ++u16;
    } else if ((b & 0xE0) == 0xC0) {
      i += 2;
      ++u16;
    } else if ((b & 0xF0) == 0xE0) {
      i += 3;
      ++u16;
    } else if ((b & 0xF8) == 0xF0) {
      i += 4;
      u16 += 2;  // Surrogate pair in UTF-16
    } else {
      ++i;
      ++u16;
    }
  }
  return u16;
}

uint32_t InputEditor::utf16_to_utf8(std::string_view s, uint32_t utf16_pos) noexcept {
  uint32_t u16 = 0;
  uint32_t i = 0;
  const uint32_t n = static_cast<uint32_t>(s.size());
  while (i < n && u16 < utf16_pos) {
    unsigned char b = static_cast<unsigned char>(s[i]);
    uint32_t bytes = 1;
    uint32_t units = 1;
    if (b < 0x80) {
      bytes = 1;
      units = 1;
    } else if ((b & 0xE0) == 0xC0) {
      bytes = 2;
      units = 1;
    } else if ((b & 0xF0) == 0xE0) {
      bytes = 3;
      units = 1;
    } else if ((b & 0xF8) == 0xF0) {
      bytes = 4;
      units = 2;
    }
    if (u16 + units > utf16_pos) {
      return std::min(n, i + bytes);
    }
    i = std::min(n, i + bytes);
    u16 += units;
  }
  return std::min(n, i);
}

std::pair<uint32_t, uint32_t> InputEditor::selection_utf16() const noexcept {
  auto [lo, hi] = selection_range();
  return {utf8_to_utf16(text_, lo), utf8_to_utf16(text_, hi)};
}

bool InputEditor::set_selection_utf16(uint32_t start_utf16, uint32_t end_utf16) noexcept {
  uint32_t a = utf16_to_utf8(text_, start_utf16);
  uint32_t b = utf16_to_utf8(text_, end_utf16);
  if (a == selection_anchor_ && b == caret_) return false;
  selection_anchor_ = a;
  caret_ = b;
  caret_affinity_upstream_ = false;
  preferred_x_.reset();
  return true;
}

uint32_t InputEditor::clamp_utf8(std::string_view s, uint32_t pos) noexcept {
  if (pos >= s.size()) return static_cast<uint32_t>(s.size());
  while (pos > 0 && is_utf8_cont(static_cast<unsigned char>(s[pos]))) {
    --pos;
  }
  return pos;
}

uint32_t InputEditor::prev_utf8(std::string_view s, uint32_t pos) noexcept {
  pos = clamp_utf8(s, pos);
  if (pos == 0) return 0;
  --pos;
  while (pos > 0 && is_utf8_cont(static_cast<unsigned char>(s[pos]))) {
    --pos;
  }
  return pos;
}

uint32_t InputEditor::next_utf8(std::string_view s, uint32_t pos) noexcept {
  pos = clamp_utf8(s, pos);
  if (pos >= s.size()) return static_cast<uint32_t>(s.size());
  ++pos;
  while (pos < s.size() && is_utf8_cont(static_cast<unsigned char>(s[pos]))) {
    ++pos;
  }
  return pos;
}

uint32_t InputEditor::prev_word(std::string_view s, uint32_t pos) noexcept {
  pos = clamp_utf8(s, pos);
  if (pos == 0) return 0;
  // Skip whitespace backward
  while (pos > 0) {
    uint32_t p = prev_utf8(s, pos);
    if (classify_at(s, p) != CharClass::Space) break;
    pos = p;
  }
  if (pos == 0) return 0;
  CharClass cls = classify_at(s, prev_utf8(s, pos));
  while (pos > 0) {
    uint32_t p = prev_utf8(s, pos);
    if (classify_at(s, p) != cls) break;
    pos = p;
  }
  return pos;
}

uint32_t InputEditor::next_word(std::string_view s, uint32_t pos) noexcept {
  pos = clamp_utf8(s, pos);
  const uint32_t n = static_cast<uint32_t>(s.size());
  if (pos >= n) return n;
  // Skip leading whitespace forward
  while (pos < n && classify_at(s, pos) == CharClass::Space) {
    pos = next_utf8(s, pos);
  }
  if (pos >= n) return n;
  CharClass cls = classify_at(s, pos);
  while (pos < n && classify_at(s, pos) == cls) {
    pos = next_utf8(s, pos);
  }
  return pos;
}

std::pair<uint32_t, uint32_t> InputEditor::word_range_at(std::string_view s, uint32_t pos) noexcept {
  pos = clamp_utf8(s, pos);
  const uint32_t n = static_cast<uint32_t>(s.size());
  if (n == 0) return {0, 0};
  if (pos == n) pos = prev_utf8(s, pos);
  CharClass cls = classify_at(s, pos);
  uint32_t start = pos;
  while (start > 0) {
    uint32_t p = prev_utf8(s, start);
    if (classify_at(s, p) != cls) break;
    start = p;
  }
  uint32_t end = next_utf8(s, pos);
  while (end < n && classify_at(s, end) == cls) {
    end = next_utf8(s, end);
  }
  return {start, end};
}

std::pair<uint32_t, uint32_t> InputEditor::paragraph_range_at(std::string_view s,
                                                              uint32_t pos) noexcept {
  pos = clamp_utf8(s, pos);
  const uint32_t n = static_cast<uint32_t>(s.size());
  uint32_t start = pos;
  while (start > 0 && s[start - 1] != '\n') --start;
  uint32_t end = pos;
  while (end < n && s[end] != '\n') ++end;
  return {start, end};
}

bool InputEditor::sync_external_value(std::string_view value) {
  if (text_ == value) {
    return false;
  }
  text_.assign(value);
  caret_ = static_cast<uint32_t>(text_.size());
  selection_anchor_ = caret_;
  caret_affinity_upstream_ = false;
  preferred_x_.reset();
  preedit_.clear();
  preedit_cursor_ = 0;
  return true;
}

void InputEditor::clamp_scroll(bool multiline, Size content_size, Size inner_size) noexcept {
  if (multiline) {
    scroll_offset_.x = 0.0f;
    Points max_y = std::max(0.0f, content_size.height - inner_size.height);
    scroll_offset_.y = std::clamp(scroll_offset_.y, 0.0f, max_y);
  } else {
    scroll_offset_.y = 0.0f;
    Points max_x = std::max(0.0f, content_size.width - inner_size.width + 2.0f);
    scroll_offset_.x = std::clamp(scroll_offset_.x, 0.0f, max_x);
  }
}

bool InputEditor::scroll_by(Points dx,
                            Points dy,
                            bool multiline,
                            Size content_size,
                            Size inner_size) {
  Point prev = scroll_offset_;
  if (multiline) {
    scroll_offset_.y += dy;
  } else {
    scroll_offset_.x += dx;
  }
  clamp_scroll(multiline, content_size, inner_size);
  return std::fabs(scroll_offset_.x - prev.x) > 0.01f ||
         std::fabs(scroll_offset_.y - prev.y) > 0.01f;
}

void InputEditor::ensure_caret_visible(bool multiline,
                                       const Bounds& caret_rect,
                                       Size content_size,
                                       Size inner_size) noexcept {
  if (multiline) {
    if (inner_size.height > 0.0f) {
      if (caret_rect.y < scroll_offset_.y) {
        scroll_offset_.y = caret_rect.y;
      } else if (caret_rect.y + caret_rect.height > scroll_offset_.y + inner_size.height) {
        scroll_offset_.y = caret_rect.y + caret_rect.height - inner_size.height;
      }
    }
  } else {
    if (inner_size.width > 0.0f) {
      if (caret_rect.x < scroll_offset_.x) {
        scroll_offset_.x = caret_rect.x;
      } else if (caret_rect.x + caret_rect.width > scroll_offset_.x + inner_size.width) {
        scroll_offset_.x = caret_rect.x + caret_rect.width - inner_size.width;
      }
    }
  }
  clamp_scroll(multiline, content_size, inner_size);
}

AttributedText InputEditor::build_display_text(const InputProps& props,
                                               bool& out_showing_placeholder) const {
  AttributedText attr;
  attr.align = props.text_align;

  TextStyle base;
  base.color = props.color;
  base.font_size = props.font_size;
  base.font_weight = props.font_weight;
  base.font_style = props.font_style;
  base.letter_spacing = props.letter_spacing;
  base.line_height = props.line_height;
  base.text_align = props.text_align;
  base.font_family = props.font_family;

  if (text_.empty() && preedit_.empty()) {
    if (!props.placeholder.empty()) {
      out_showing_placeholder = true;
      TextStyle ph = base;
      ph.color = props.placeholder_color;
      attr.spans.push_back(TextSpan{props.placeholder, std::move(ph)});
    } else {
      out_showing_placeholder = false;
    }
    return attr;
  }

  out_showing_placeholder = false;

  auto mask_bullets = [](std::string_view s) {
    std::string out;
    size_t pos = 0;
    while (pos < s.size()) {
      out += "\xE2\x80\xA2";  // U+2022 BULLET
      ++pos;
      while (pos < s.size() && is_utf8_cont(static_cast<unsigned char>(s[pos]))) {
        ++pos;
      }
    }
    return out;
  };

  if (props.secure_text_entry) {
    if (preedit_.empty()) {
      attr.spans.push_back(TextSpan{mask_bullets(text_), std::move(base)});
    } else {
      uint32_t c = clamp_utf8(text_, caret_);
      std::string prefix = mask_bullets(std::string_view(text_).substr(0, c));
      std::string suffix = mask_bullets(std::string_view(text_).substr(c));
      if (!prefix.empty()) attr.spans.push_back(TextSpan{std::move(prefix), base});
      TextStyle pe = base;
      pe.text_decoration_line = TextDecorationLine::Underline;
      attr.spans.push_back(TextSpan{mask_bullets(preedit_), std::move(pe)});
      if (!suffix.empty()) attr.spans.push_back(TextSpan{std::move(suffix), std::move(base)});
    }
    return attr;
  }

  if (preedit_.empty() && props.highlights.empty()) {
    attr.spans.push_back(TextSpan{text_, std::move(base)});
    return attr;
  }

  struct ByteHighlight {
    uint32_t start = 0;
    uint32_t end = 0;
    const InputHighlight* hl = nullptr;
  };
  std::vector<ByteHighlight> bhs;
  if (!props.highlights.empty()) {
    bhs.reserve(props.highlights.size());
    for (const auto& h : props.highlights) {
      if (h.end <= h.start) continue;
      uint32_t bs = utf16_to_utf8(text_, h.start);
      uint32_t be = utf16_to_utf8(text_, h.end);
      if (be > bs) bhs.push_back(ByteHighlight{bs, be, &h});
    }
    std::stable_sort(bhs.begin(), bhs.end(), [](const ByteHighlight& a, const ByteHighlight& b) {
      return a.start < b.start;
    });
  }

  auto emit_highlighted_slice = [&](uint32_t slice_start, uint32_t slice_end) {
    if (slice_end <= slice_start) return;
    if (bhs.empty()) {
      attr.spans.push_back(TextSpan{text_.substr(slice_start, slice_end - slice_start), base});
      return;
    }
    uint32_t cursor = slice_start;
    for (const auto& bh : bhs) {
      if (bh.end <= cursor) continue;
      if (bh.start >= slice_end) break;
      uint32_t hs = std::max(cursor, bh.start);
      uint32_t he = std::min(slice_end, bh.end);
      if (hs > cursor) {
        attr.spans.push_back(TextSpan{text_.substr(cursor, hs - cursor), base});
      }
      if (he > hs) {
        TextStyle hs_style = base;
        if (bh.hl->color.has_value()) hs_style.color = *bh.hl->color;
        if (bh.hl->background_color.has_value()) hs_style.background_color = *bh.hl->background_color;
        if (bh.hl->font_weight.has_value()) hs_style.font_weight = *bh.hl->font_weight;
        if (bh.hl->underline) hs_style.text_decoration_line = TextDecorationLine::Underline;
        if (bh.hl->border_radius > 0.0f) hs_style.bg_radius = bh.hl->border_radius;
        if (bh.hl->padding_x > 0.0f) hs_style.bg_padding_x = bh.hl->padding_x;
        attr.spans.push_back(TextSpan{text_.substr(hs, he - hs), std::move(hs_style)});
        cursor = he;
      }
    }
    if (cursor < slice_end) {
      attr.spans.push_back(TextSpan{text_.substr(cursor, slice_end - cursor), base});
    }
  };

  if (preedit_.empty()) {
    emit_highlighted_slice(0, static_cast<uint32_t>(text_.size()));
    return attr;
  }

  uint32_t c = clamp_utf8(text_, caret_);
  emit_highlighted_slice(0, c);
  TextStyle pe = base;
  pe.text_decoration_line = TextDecorationLine::Underline;
  pe.background_color = Color::rgba(0.23f, 0.51f, 0.96f, 0.14f);
  attr.spans.push_back(TextSpan{preedit_, std::move(pe)});
  emit_highlighted_slice(c, static_cast<uint32_t>(text_.size()));
  return attr;
}

uint32_t InputEditor::logical_to_display_byte(uint32_t logical_byte,
                                              const InputProps& props,
                                              bool include_preedit_cursor) const noexcept {
  uint32_t lb = clamp_utf8(text_, logical_byte);
  if (!props.secure_text_entry) {
    if (preedit_.empty()) return lb;
    uint32_t c = clamp_utf8(text_, caret_);
    if (lb < c) return lb;
    if (lb == c && include_preedit_cursor) {
      return c + clamp_utf8(preedit_, preedit_cursor_);
    }
    return lb + static_cast<uint32_t>(preedit_.size());
  }

  auto count_chars = [](std::string_view s, uint32_t end) -> uint32_t {
    uint32_t cnt = 0;
    uint32_t limit = std::min<uint32_t>(end, static_cast<uint32_t>(s.size()));
    for (uint32_t i = 0; i < limit; ++i) {
      if (!is_utf8_cont(static_cast<unsigned char>(s[i]))) ++cnt;
    }
    return cnt;
  };

  constexpr uint32_t kBulletBytes = 3;
  uint32_t chars_before = count_chars(text_, lb);
  if (preedit_.empty()) return chars_before * kBulletBytes;
  uint32_t c = clamp_utf8(text_, caret_);
  if (lb < c) return chars_before * kBulletBytes;
  if (lb == c && include_preedit_cursor) {
    return (chars_before + count_chars(preedit_, clamp_utf8(preedit_, preedit_cursor_))) *
           kBulletBytes;
  }
  return (chars_before + count_chars(preedit_, static_cast<uint32_t>(preedit_.size()))) *
         kBulletBytes;
}

uint32_t InputEditor::display_to_logical_byte(uint32_t display_byte,
                                              const InputProps& props) const noexcept {
  if (!props.secure_text_entry) {
    if (preedit_.empty()) return clamp_utf8(text_, display_byte);
    uint32_t c = clamp_utf8(text_, caret_);
    if (display_byte <= c) return clamp_utf8(text_, display_byte);
    if (display_byte <= c + preedit_.size()) return c;
    return clamp_utf8(text_, display_byte - static_cast<uint32_t>(preedit_.size()));
  }
  constexpr uint32_t kBulletBytes = 3;
  uint32_t target_chars = display_byte / kBulletBytes;
  uint32_t pos = 0;
  uint32_t cnt = 0;
  while (pos < text_.size() && cnt < target_chars) {
    pos = next_utf8(text_, pos);
    ++cnt;
  }
  return pos;
}

void InputEditor::push_undo() {
  if (undo_stack_.size() >= kMaxUndoEntries) {
    undo_stack_.erase(undo_stack_.begin());
  }
  undo_stack_.push_back(UndoEntry{text_, caret_, selection_anchor_});
  redo_stack_.clear();
}

bool InputEditor::delete_selection_no_undo() {
  if (!has_selection()) return false;
  auto [a, b] = selection_range();
  text_.erase(a, b - a);
  caret_ = a;
  selection_anchor_ = a;
  caret_affinity_upstream_ = false;
  preferred_x_.reset();
  return true;
}

InputEditResult InputEditor::insert_text(std::string_view raw_text, const InputProps& props) {
  return insert_text_at(raw_text, props, std::nullopt, std::nullopt);
}

InputEditResult InputEditor::insert_text_at(std::string_view raw_text,
                                            const InputProps& props,
                                            std::optional<uint32_t> replace_start_utf16,
                                            std::optional<uint32_t> replace_end_utf16) {
  InputEditResult res;
  if (!props.editable) return res;
  if (replace_start_utf16.has_value() || replace_end_utf16.has_value()) {
    uint32_t cur_end = utf8_to_utf16(text_, caret_);
    uint32_t s = replace_start_utf16.value_or(cur_end);
    uint32_t e = replace_end_utf16.value_or(s);
    if (s > e) std::swap(s, e);
    set_selection_utf16(s, e);
  }
  std::string clean = sanitize_insert_text(raw_text, props.multiline);
  if (clean.empty() && !has_selection()) return res;

  push_undo();
  delete_selection_no_undo();
  caret_ = clamp_utf8(text_, caret_);
  text_.insert(caret_, clean);
  caret_ += static_cast<uint32_t>(clean.size());
  selection_anchor_ = caret_;
  caret_affinity_upstream_ = false;
  preferred_x_.reset();
  preedit_.clear();
  preedit_cursor_ = 0;

  res.handled = true;
  res.text_changed = true;
  res.visual_changed = true;
  return res;
}

bool InputEditor::set_preedit(std::string_view preedit, uint32_t cursor_bytes) {
  uint32_t clamped_cur = clamp_utf8(preedit, cursor_bytes);
  if (preedit_ == preedit && preedit_cursor_ == clamped_cur) return false;
  preedit_.assign(preedit);
  preedit_cursor_ = clamped_cur;
  return true;
}

InputEditResult InputEditor::commit_ime(std::string_view text, const InputProps& props) {
  bool had_preedit = !preedit_.empty();
  preedit_.clear();
  preedit_cursor_ = 0;
  if (text.empty()) {
    InputEditResult res;
    res.handled = had_preedit;
    res.visual_changed = had_preedit;
    return res;
  }
  return insert_text(text, props);
}

InputEditResult InputEditor::handle_key_down(const KeyEvent& ev,
                                             const InputProps& props,
                                             const PreparedText* layout,
                                             Size inner_size) {
  InputEditResult res;
  const bool primary_mod = ev.ctrl || ev.meta;

  // Shift+Insert is the standard secondary paste shortcut on Linux / Windows.
  if (ev.shift && !primary_mod && !ev.alt &&
      (ev.key == "Insert" || ev.key == "KP_Insert")) {
    if (props.editable) {
      res.request_paste = true;
    }
    res.handled = true;
    return res;
  }

  // 1. Shortcuts (Ctrl/Cmd + A / C / X / V / Z / Y)
  if (primary_mod && !ev.alt && ev.key.size() == 1) {
    char ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ev.key[0])));
    if (ch == 'a') {
      selection_anchor_ = 0;
      caret_ = static_cast<uint32_t>(text_.size());
      caret_affinity_upstream_ = false;
      preferred_x_.reset();
      res.handled = true;
      res.visual_changed = true;
      return res;
    }
    if (ch == 'c') {
      if (!has_selection()) {
        // Do not swallow Ctrl+C when the input has no active selection so <Text>/<Selectable> copy works.
        res.handled = false;
        return res;
      }
      if (!props.secure_text_entry) {
        auto [a, b] = selection_range();
        res.clipboard_write = text_.substr(a, b - a);
      }
      res.handled = true;
      return res;
    }
    if (ch == 'x') {
      if (has_selection()) {
        auto [a, b] = selection_range();
        if (!props.secure_text_entry) {
          res.clipboard_write = text_.substr(a, b - a);
        }
        if (props.editable) {
          push_undo();
          delete_selection_no_undo();
          res.text_changed = true;
          res.visual_changed = true;
        }
      }
      res.handled = true;
      return res;
    }
    if (ch == 'v') {
      if (props.editable) {
        res.request_paste = true;
      }
      res.handled = true;
      return res;
    }
    if (ch == 'z' && !ev.shift) {
      if (props.editable && !undo_stack_.empty()) {
        redo_stack_.push_back(UndoEntry{text_, caret_, selection_anchor_});
        UndoEntry prev = std::move(undo_stack_.back());
        undo_stack_.pop_back();
        text_ = std::move(prev.text);
        caret_ = clamp_utf8(text_, prev.caret);
        selection_anchor_ = clamp_utf8(text_, prev.anchor);
        caret_affinity_upstream_ = false;
        preferred_x_.reset();
        preedit_.clear();
        preedit_cursor_ = 0;
        res.text_changed = true;
        res.visual_changed = true;
      }
      res.handled = true;
      return res;
    }
    if (ch == 'y' || (ch == 'z' && ev.shift)) {
      if (props.editable && !redo_stack_.empty()) {
        undo_stack_.push_back(UndoEntry{text_, caret_, selection_anchor_});
        UndoEntry next = std::move(redo_stack_.back());
        redo_stack_.pop_back();
        text_ = std::move(next.text);
        caret_ = clamp_utf8(text_, next.caret);
        selection_anchor_ = clamp_utf8(text_, next.anchor);
        caret_affinity_upstream_ = false;
        preferred_x_.reset();
        preedit_.clear();
        preedit_cursor_ = 0;
        res.text_changed = true;
        res.visual_changed = true;
      }
      res.handled = true;
      return res;
    }
  }

  // 2. Navigation keys (ArrowLeft/Right/Up/Down, Home, End, PageUp, PageDown)
  auto move_to = [&](uint32_t new_pos, bool extend_selection, bool keep_pref_x = false) {
    caret_ = clamp_utf8(text_, new_pos);
    if (!extend_selection) {
      selection_anchor_ = caret_;
    }
    if (!keep_pref_x) {
      preferred_x_.reset();
    }
    res.handled = true;
    res.visual_changed = true;
  };

  if (ev.key == "ArrowLeft") {
    caret_affinity_upstream_ = false;
    if (!ev.shift && has_selection() && !primary_mod) {
      move_to(selection_range().first, false);
    } else if (primary_mod) {
      move_to(prev_word(text_, caret_), ev.shift);
    } else {
      move_to(prev_utf8(text_, caret_), ev.shift);
    }
    return res;
  }
  if (ev.key == "ArrowRight") {
    caret_affinity_upstream_ = false;
    if (!ev.shift && has_selection() && !primary_mod) {
      move_to(selection_range().second, false);
    } else if (primary_mod) {
      move_to(next_word(text_, caret_), ev.shift);
    } else {
      move_to(next_utf8(text_, caret_), ev.shift);
    }
    return res;
  }
  if (ev.key == "Home") {
    caret_affinity_upstream_ = false;
    if (primary_mod || !props.multiline) {
      move_to(0, ev.shift);
    } else if (layout && layout->has_line_metrics && !layout->line_metrics.empty()) {
      uint32_t disp = logical_to_display_byte(caret_, props);
      uint32_t disp_start = layout->line_start_offset(disp, caret_affinity_upstream_);
      move_to(display_to_logical_byte(disp_start, props), ev.shift);
    } else {
      move_to(paragraph_range_at(text_, caret_).first, ev.shift);
    }
    return res;
  }
  if (ev.key == "End") {
    if (primary_mod || !props.multiline) {
      caret_affinity_upstream_ = false;
      move_to(static_cast<uint32_t>(text_.size()), ev.shift);
    } else if (layout && layout->has_line_metrics && !layout->line_metrics.empty()) {
      uint32_t disp = logical_to_display_byte(caret_, props);
      bool upstream = false;
      uint32_t disp_end = layout->line_end_offset(disp, caret_affinity_upstream_, &upstream);
      caret_affinity_upstream_ = upstream;
      move_to(display_to_logical_byte(disp_end, props), ev.shift);
    } else {
      caret_affinity_upstream_ = false;
      move_to(paragraph_range_at(text_, caret_).second, ev.shift);
    }
    return res;
  }
  if (ev.key == "ArrowUp" || ev.key == "ArrowDown" || ev.key == "PageUp" || ev.key == "PageDown") {
    bool is_up = (ev.key == "ArrowUp" || ev.key == "PageUp");
    if (!props.multiline) {
      caret_affinity_upstream_ = false;
      move_to(is_up ? 0u : static_cast<uint32_t>(text_.size()), ev.shift);
      return res;
    }
    int delta = is_up ? -1 : 1;
    if (ev.key == "PageUp" || ev.key == "PageDown") {
      Points line_h = props.line_height.value_or(std::ceil(props.font_size * 1.35f));
      int page_lines = std::max(1, static_cast<int>(std::floor(inner_size.height / std::max(1.0f, line_h))));
      delta = is_up ? -page_lines : page_lines;
    }
    if (layout && layout->has_line_metrics && !layout->line_metrics.empty()) {
      uint32_t base_caret = caret_;
      if (!ev.shift && has_selection()) {
        base_caret = is_up ? selection_range().first : selection_range().second;
      }
      uint32_t disp = logical_to_display_byte(base_caret, props);
      Points pref = preferred_x_.value_or(-1.0f);
      bool upstream = caret_affinity_upstream_;
      uint32_t next_disp = layout->move_vertical(disp, delta, pref, upstream);
      preferred_x_ = pref;
      caret_affinity_upstream_ = upstream;
      move_to(display_to_logical_byte(next_disp, props), ev.shift, /*keep_pref_x=*/true);
      return res;
    }
    caret_affinity_upstream_ = false;
    move_to(is_up ? 0u : static_cast<uint32_t>(text_.size()), ev.shift);
    return res;
  }

  // 3. Editing keys (require editable == true)
  if (!props.editable) return res;

  if (ev.key == "Enter" || ev.key == "Return") {
    if (props.multiline) {
      if (!ev.ctrl && !ev.alt && !ev.meta) {
        return insert_text("\n", props);
      }
    } else if (!ev.ctrl && !ev.shift && !ev.alt && !ev.meta) {
      res.handled = true;
      res.submitted = true;
      return res;
    }
    return res;
  }

  if (ev.key == "Backspace" || ev.key == "BackSpace") {
    if (has_selection()) {
      push_undo();
      delete_selection_no_undo();
      res.handled = true;
      res.text_changed = true;
      res.visual_changed = true;
      return res;
    }
    if (caret_ > 0) {
      push_undo();
      uint32_t target = primary_mod ? prev_word(text_, caret_) : prev_utf8(text_, caret_);
      text_.erase(target, caret_ - target);
      caret_ = target;
      selection_anchor_ = target;
      caret_affinity_upstream_ = false;
      preferred_x_.reset();
      res.handled = true;
      res.text_changed = true;
      res.visual_changed = true;
      return res;
    }
    res.handled = true;
    return res;
  }

  if (ev.key == "Delete") {
    if (has_selection()) {
      push_undo();
      delete_selection_no_undo();
      res.handled = true;
      res.text_changed = true;
      res.visual_changed = true;
      return res;
    }
    if (caret_ < text_.size()) {
      push_undo();
      uint32_t target = primary_mod ? next_word(text_, caret_) : next_utf8(text_, caret_);
      text_.erase(caret_, target - caret_);
      selection_anchor_ = caret_;
      caret_affinity_upstream_ = false;
      preferred_x_.reset();
      res.handled = true;
      res.text_changed = true;
      res.visual_changed = true;
      return res;
    }
    res.handled = true;
    return res;
  }

  // 4. Printable character insertion
  if (!ev.ctrl && !ev.alt && !ev.meta && is_printable_utf8_key(ev.key)) {
    return insert_text(ev.key, props);
  }

  return res;
}

bool InputEditor::handle_pointer_down(Points content_x,
                                      Points content_y,
                                      bool shift,
                                      int click_count,
                                      const InputProps& props,
                                      const PreparedText* layout) {
  uint32_t hit = static_cast<uint32_t>(text_.size());
  bool upstream = false;
  if (layout && layout->has_line_metrics && !layout->line_metrics.empty() && !text_.empty()) {
    uint32_t disp = layout->hit_test(content_x, content_y, &upstream);
    hit = display_to_logical_byte(disp, props);
  } else if (text_.empty()) {
    hit = 0;
  }

  preferred_x_.reset();
  if (click_count >= 3) {
    auto [a, b] = paragraph_range_at(text_, hit);
    selection_anchor_ = a;
    caret_ = b;
    caret_affinity_upstream_ = false;
    dragging_ = false;
    return true;
  }
  if (click_count == 2) {
    auto [a, b] = word_range_at(text_, hit);
    selection_anchor_ = a;
    caret_ = b;
    caret_affinity_upstream_ = false;
    dragging_ = false;
    return true;
  }

  caret_ = clamp_utf8(text_, hit);
  caret_affinity_upstream_ = upstream;
  if (!shift) {
    selection_anchor_ = caret_;
  }
  dragging_ = true;
  return true;
}

bool InputEditor::handle_pointer_move(Points content_x,
                                      Points content_y,
                                      const InputProps& props,
                                      const PreparedText* layout) {
  if (!dragging_) return false;
  uint32_t hit = static_cast<uint32_t>(text_.size());
  bool upstream = false;
  if (layout && layout->has_line_metrics && !layout->line_metrics.empty() && !text_.empty()) {
    uint32_t disp = layout->hit_test(content_x, content_y, &upstream);
    hit = display_to_logical_byte(disp, props);
  } else if (text_.empty()) {
    hit = 0;
  }

  uint32_t prev_caret = caret_;
  bool prev_up = caret_affinity_upstream_;
  caret_ = clamp_utf8(text_, hit);
  caret_affinity_upstream_ = upstream;
  preferred_x_.reset();
  return caret_ != prev_caret || caret_affinity_upstream_ != prev_up;
}

}  // namespace cppsh
