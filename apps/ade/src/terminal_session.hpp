#pragma once

#include "cppsh/core/extension.hpp"

#include <vterm.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace cppsh {
class Engine;
}

namespace cppsh::ade {

struct TerminalRgb {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;

  bool operator==(const TerminalRgb&) const = default;
};

struct TerminalPalette {
  TerminalRgb bg{15, 17, 23};
  TerminalRgb fg{226, 232, 240};
  TerminalRgb cursor{122, 162, 247};
  TerminalRgb selection_bg{54, 74, 130};
  bool has_ansi = false;
  TerminalRgb ansi[16]{
      {21, 22, 30},    {247, 118, 142}, {158, 206, 106}, {224, 175, 104},
      {122, 162, 247}, {187, 154, 247}, {125, 207, 255}, {169, 177, 214},
      {65, 72, 104},   {247, 118, 142}, {158, 206, 106}, {224, 175, 104},
      {122, 162, 247}, {187, 154, 247}, {125, 207, 255}, {192, 202, 245},
  };

  bool operator==(const TerminalPalette&) const = default;
};

struct TerminalCell {
  uint32_t chars[VTERM_MAX_CHARS_PER_CELL]{};
  uint8_t width = 1;  // 0 = continuation of wide char, 1 = normal, 2 = wide
  TerminalRgb fg{226, 232, 240};
  TerminalRgb bg{15, 17, 23};
  bool default_bg = true;
  bool bold = false;
  bool italic = false;
  bool underline = false;
  bool strike = false;
  bool conceal = false;
};

struct TerminalRow {
  std::vector<TerminalCell> cells;
};

struct TerminalViewportSnapshot {
  int rows = 24;
  int cols = 80;
  int scrollback_lines = 0;
  int scroll_offset = 0;  // clamped lines scrolled up into scrollback
  int cursor_row = 0;
  int cursor_col = 0;
  bool cursor_visible = true;
  int cursor_shape = VTERM_PROP_CURSORSHAPE_BLOCK;
  bool alt_screen = false;
  bool exited = false;
  int exit_code = 0;
  std::string title;
  TerminalPalette palette;
  std::vector<TerminalRow> lines;  // size == rows
};

struct TerminalStartOptions {
  std::string cwd;
  std::string shell;  // empty -> $SHELL or /bin/sh
  std::vector<std::string> args;  // optional explicit argv[1..] (used by tests)
  int rows = 24;
  int cols = 80;
  size_t max_scrollback = 5000;
};

struct TerminalCallbacks {
  std::function<void()> on_damage;
  std::function<void(const std::string& title)> on_title;
  std::function<void(int exit_code)> on_exit;
  std::function<void()> on_bell;
};

/// Parses "#rrggbb" or "#rgb" hex string into TerminalRgb.
[[nodiscard]] std::optional<TerminalRgb> parse_terminal_hex_color(std::string_view hex) noexcept;

/// Encodes a cell's UTF-32 codepoint sequence to UTF-8.
[[nodiscard]] std::string encode_terminal_cell_utf8(const TerminalCell& cell);

/// Headless POSIX PTY + libvterm terminal session (thread-safe, zero GTK deps).
class TerminalSession {
 public:
  explicit TerminalSession(std::string session_id);
  ~TerminalSession();

  TerminalSession(const TerminalSession&) = delete;
  TerminalSession& operator=(const TerminalSession&) = delete;

  [[nodiscard]] const std::string& id() const noexcept { return id_; }

  bool start(const TerminalStartOptions& opts);
  bool restart(const std::string& cwd = {});
  void stop();

  void set_callbacks(TerminalCallbacks callbacks);
  /// Optional view observer invoked on screen damage with scrollback line delta.
  /// Independent of `set_callbacks` so attaching/detaching views never clobbers
  /// `TerminalManager` lifecycle callbacks.
  void set_view_callback(std::function<void(int scrollback_delta)> cb);
  void set_palette(const TerminalPalette& palette);

  [[nodiscard]] int master_fd() const noexcept;
  /// Linux pidfd that becomes readable when the child exits (or -1 if unavailable).
  [[nodiscard]] int pid_fd() const noexcept;
  [[nodiscard]] bool is_running() const noexcept;
  [[nodiscard]] bool has_exited() const noexcept;
  [[nodiscard]] int exit_code() const noexcept;
  [[nodiscard]] std::string cwd() const;
  [[nodiscard]] std::string title() const;

  /// Drains non-blocking output from the PTY master fd into libvterm.
  /// Returns true if screen/state changed or process exited.
  bool read_available();

  /// Writes raw bytes directly to the PTY master fd.
  void write_bytes(std::string_view bytes);

  /// Sends a key / unicode character / bracketed paste through libvterm.
  void send_key(VTermKey key, VTermModifier mod = VTERM_MOD_NONE);
  void send_unichar(uint32_t codepoint, VTermModifier mod = VTERM_MOD_NONE);
  void send_paste(std::string_view utf8);
  void send_focus(bool focused);

  void resize(int rows, int cols);
  void clear_scrollback();

  /// Copies the current visible viewport (combining scrollback + live screen).
  void snapshot_viewport(int scroll_offset, TerminalViewportSnapshot& out) const;

  /// Extracts UTF-8 text in absolute coordinates (0 .. scrollback_lines + rows - 1).
  [[nodiscard]] std::string extract_text(int start_abs_row,
                                         int start_col,
                                         int end_abs_row,
                                         int end_col) const;

  [[nodiscard]] int total_lines() const noexcept;
  [[nodiscard]] int scrollback_lines() const noexcept;

  /// Used by tests to feed raw VT bytes without spawning a PTY.
  void feed_vt_bytes_for_test(std::string_view bytes);

 private:
  void init_vterm_locked(int rows, int cols);
  void destroy_vterm_locked();
  void stop_process_locked();
  void reap_child_locked(bool block);
  void apply_palette_locked();
  TerminalCell convert_cell_locked(const VTermScreenCell& raw) const;
  void write_fd_locked(const char* data, size_t len);

  static void cb_output(const char* s, size_t len, void* user);
  static int cb_damage(VTermRect rect, void* user);
  static int cb_movecursor(VTermPos pos, VTermPos oldpos, int visible, void* user);
  static int cb_settermprop(VTermProp prop, VTermValue* val, void* user);
  static int cb_bell(void* user);
  static int cb_sb_pushline(int cols, const VTermScreenCell* cells, void* user);
  static int cb_sb_popline(int cols, VTermScreenCell* cells, void* user);
  static int cb_sb_clear(void* user);

  std::string id_;
  mutable std::mutex mu_;

  VTerm* vt_ = nullptr;
  VTermScreen* screen_ = nullptr;
  VTermState* state_ = nullptr;

  int master_fd_ = -1;
  int pid_fd_ = -1;
  int child_pid_ = -1;
  int rows_ = 24;
  int cols_ = 80;
  size_t max_scrollback_ = 5000;
  std::string cwd_;
  std::string shell_;
  std::vector<std::string> args_;

  VTermPos cursor_pos_{0, 0};
  bool cursor_visible_ = true;
  int cursor_shape_ = VTERM_PROP_CURSORSHAPE_BLOCK;
  bool alt_screen_ = false;
  bool exited_ = false;
  int exit_code_ = 0;
  std::string title_;
  std::string pending_title_;

  TerminalPalette palette_;
  std::deque<TerminalRow> scrollback_;

  TerminalCallbacks callbacks_;
  std::function<void(int scrollback_delta)> view_callback_;

  // Transient notification flags gathered while holding mu_ and dispatched after unlock.
  bool dirty_flag_ = false;
  bool title_changed_flag_ = false;
  bool bell_flag_ = false;
  bool exit_changed_flag_ = false;
};

using TerminalEventSink = std::function<void(const std::string& event, NativeValue payload)>;

/// Persistent multi-session terminal manager with a dedicated background poll thread
/// that drains PTY output, parses libvterm, and reaps exiting shells off the GTK main thread.
class TerminalManager {
 public:
  TerminalManager();
  ~TerminalManager();

  TerminalManager(const TerminalManager&) = delete;
  TerminalManager& operator=(const TerminalManager&) = delete;

  void set_engine(cppsh::Engine* engine);
  void set_event_sink(TerminalEventSink sink);

  std::shared_ptr<TerminalSession> get_or_create(const std::string& session_id,
                                                 const TerminalStartOptions& opts,
                                                 bool* created_out = nullptr);
  std::shared_ptr<TerminalSession> find(const std::string& session_id) const;
  bool restart(const std::string& session_id, const std::string& cwd = {});
  bool clear(const std::string& session_id);
  bool close(const std::string& session_id);
  std::vector<std::string> list_ids() const;
  void shutdown_all();

 private:
  class PollerPauseGuard;

  void ensure_poller_started_locked();
  void wake_poller() noexcept;
  void poller_loop();
  void emit_event(const std::string& event, NativeValue payload);
  void attach_session_callbacks(const std::shared_ptr<TerminalSession>& session);

  mutable std::mutex mu_;
  std::condition_variable paused_cv_;
  std::condition_variable resume_cv_;
  std::unordered_map<std::string, std::shared_ptr<TerminalSession>> sessions_;

  cppsh::Engine* engine_ = nullptr;
  TerminalEventSink event_sink_;

  int wake_fd_ = -1;
  bool poller_running_ = false;
  bool poller_stop_ = false;
  bool poller_in_poll_ = false;
  int pause_count_ = 0;
  std::thread poller_thread_;
};

/// Registers the `host/terminal` NativeRegistry module for JS tab/session management.
void register_host_terminal(NativeRegistry& registry, std::shared_ptr<TerminalManager> manager);

}  // namespace cppsh::ade
