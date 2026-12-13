#include "cppsh/core/keymap.hpp"

#include <cctype>
#include <string>

namespace cppsh {

namespace {

std::string_view trim_sv(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
  return sv;
}

std::string to_lower_ascii(std::string_view sv) {
  std::string out(sv);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string canonicalize_key_name(std::string_view raw) {
  std::string k = to_lower_ascii(trim_sv(raw));
  if (k == "esc") return "escape";
  if (k == "return") return "enter";
  if (k == "space" || k == "spacebar") return " ";
  if (k == "up") return "arrowup";
  if (k == "down") return "arrowdown";
  if (k == "left") return "arrowleft";
  if (k == "right") return "arrowright";
  if (k == "del") return "delete";
  if (k == "bs") return "backspace";
  if (k == "plus") return "+";
  return k;
}

}  // namespace

std::optional<Keystroke> Keystroke::parse(std::string_view spec) {
  spec = trim_sv(spec);
  if (spec.empty()) return std::nullopt;

  Keystroke ks;
  // Support literal "+" as the key itself (e.g. "mod++" or "+").
  size_t pos = 0;
  std::string raw_key;
  while (pos < spec.size()) {
    size_t plus = spec.find('+', pos);
    if (plus == std::string_view::npos) {
      raw_key = std::string(trim_sv(spec.substr(pos)));
      break;
    }
    if (plus == pos && pos + 1 == spec.size()) {
      raw_key = "+";
      break;
    }
    std::string tok = to_lower_ascii(trim_sv(spec.substr(pos, plus - pos)));
    pos = plus + 1;
    if (tok == "mod" || tok == "primary") {
      ks.mod = true;
    } else if (tok == "ctrl" || tok == "control") {
      ks.ctrl = true;
    } else if (tok == "shift") {
      ks.shift = true;
    } else if (tok == "alt" || tok == "opt" || tok == "option") {
      ks.alt = true;
    } else if (tok == "meta" || tok == "cmd" || tok == "command" || tok == "super") {
      ks.meta = true;
    } else if (!tok.empty()) {
      // Unknown modifier
      return std::nullopt;
    }
  }

  ks.key = canonicalize_key_name(raw_key);
  if (ks.key.empty()) return std::nullopt;
  return ks;
}

KeymapWhen Keystroke::parse_when(std::string_view sv) noexcept {
  sv = trim_sv(sv);
  if (sv == "editing") return KeymapWhen::Editing;
  if (sv == "notEditing" || sv == "not-editing") return KeymapWhen::NotEditing;
  return KeymapWhen::Always;
}

bool Keystroke::matches(const KeyEvent& ev) const noexcept {
  if (key.empty()) return false;
  std::string ev_key = canonicalize_key_name(ev.key);
  if (ev_key != key) return false;

  if (mod) {
    // "mod" matches either Ctrl or Meta (cross-platform primary accelerator).
    if (!(ev.ctrl || ev.meta)) return false;
    if (ctrl && !ev.ctrl) return false;
    if (meta && !ev.meta) return false;
  } else {
    if (ev.ctrl != ctrl) return false;
    if (ev.meta != meta) return false;
  }

  if (ev.alt != alt) return false;
  // For non-alphanumeric shifted symbols like "?" (typed with Shift+/), allow shift mismatch only
  // when the binding itself specified a symbol key without explicit `shift`.
  bool is_single_punct = (key.size() == 1 && !std::isalnum(static_cast<unsigned char>(key[0])) &&
                          key[0] != ' ');
  if (!is_single_punct || shift) {
    if (ev.shift != shift) return false;
  }
  return true;
}

}  // namespace cppsh
