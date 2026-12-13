#pragma once

#include "cppsh/core/ops.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace cppsh {

enum class KeymapWhen : uint8_t {
  Always = 0,
  Editing = 1,
  NotEditing = 2,
};

// Parsed declarative keyboard shortcut (e.g. "mod+k", "ctrl+shift+p", "escape", "alt+up").
struct Keystroke {
  std::string key;  // Canonical lower-case key name (e.g. "k", "escape", "enter", "arrowup", "f5")
  bool ctrl = false;
  bool shift = false;
  bool alt = false;
  bool meta = false;
  bool mod = false;  // Platform primary modifier: matches ctrl or meta on Linux/desktop.

  bool operator==(const Keystroke&) const = default;

  static std::optional<Keystroke> parse(std::string_view spec);
  static KeymapWhen parse_when(std::string_view sv) noexcept;

  [[nodiscard]] bool matches(const KeyEvent& ev) const noexcept;
};

}  // namespace cppsh
