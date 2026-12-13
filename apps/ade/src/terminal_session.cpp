#include "terminal_session.hpp"

#include "cppsh/engine/engine.hpp"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace cppsh::ade {

namespace {

int hex_nibble(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

void append_utf8(std::string& out, uint32_t cp) {
  if (cp == 0 || cp > 0x10FFFFu) return;
  if (cp < 0x80u) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800u) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp < 0x10000u) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

std::string resolve_default_shell() {
  if (const char* env_shell = std::getenv("SHELL"); env_shell && *env_shell != '\0') {
    if (access(env_shell, X_OK) == 0) return std::string(env_shell);
  }
  for (const char* cand : {"/bin/bash", "/usr/bin/bash", "/bin/zsh", "/bin/sh"}) {
    if (access(cand, X_OK) == 0) return std::string(cand);
  }
  return "/bin/sh";
}

}  // namespace

std::optional<TerminalRgb> parse_terminal_hex_color(std::string_view hex) noexcept {
  if (hex.empty()) return std::nullopt;
  if (hex.front() == '#') hex.remove_prefix(1);
  if (hex.size() == 3) {
    int r = hex_nibble(hex[0]);
    int g = hex_nibble(hex[1]);
    int b = hex_nibble(hex[2]);
    if (r < 0 || g < 0 || b < 0) return std::nullopt;
    return TerminalRgb{static_cast<uint8_t>(r * 17),
                       static_cast<uint8_t>(g * 17),
                       static_cast<uint8_t>(b * 17)};
  }
  if (hex.size() == 6 || hex.size() == 8) {
    int r1 = hex_nibble(hex[0]), r2 = hex_nibble(hex[1]);
    int g1 = hex_nibble(hex[2]), g2 = hex_nibble(hex[3]);
    int b1 = hex_nibble(hex[4]), b2 = hex_nibble(hex[5]);
    if (r1 < 0 || r2 < 0 || g1 < 0 || g2 < 0 || b1 < 0 || b2 < 0) return std::nullopt;
    return TerminalRgb{static_cast<uint8_t>((r1 << 4) | r2),
                       static_cast<uint8_t>((g1 << 4) | g2),
                       static_cast<uint8_t>((b1 << 4) | b2)};
  }
  return std::nullopt;
}

std::string encode_terminal_cell_utf8(const TerminalCell& cell) {
  std::string out;
  if (cell.chars[0] == 0) return out;
  out.reserve(6);
  for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL; ++i) {
    if (cell.chars[i] == 0) break;
    append_utf8(out, cell.chars[i]);
  }
  return out;
}

TerminalSession::TerminalSession(std::string session_id) : id_(std::move(session_id)) {
  init_vterm_locked(rows_, cols_);
}

TerminalSession::~TerminalSession() {
  stop();
  std::lock_guard<std::mutex> lock(mu_);
  destroy_vterm_locked();
}

void TerminalSession::init_vterm_locked(int rows, int cols) {
  destroy_vterm_locked();
  rows_ = std::max(2, rows);
  cols_ = std::max(4, cols);

  vt_ = vterm_new(rows_, cols_);
  vterm_set_utf8(vt_, 1);
  vterm_output_set_callback(vt_, &TerminalSession::cb_output, this);

  state_ = vterm_obtain_state(vt_);
  screen_ = vterm_obtain_screen(vt_);

  static const VTermScreenCallbacks kScreenCbs = {
      /*damage=*/&TerminalSession::cb_damage,
      /*moverect=*/nullptr,
      /*movecursor=*/&TerminalSession::cb_movecursor,
      /*settermprop=*/&TerminalSession::cb_settermprop,
      /*bell=*/&TerminalSession::cb_bell,
      /*resize=*/nullptr,
      /*sb_pushline=*/&TerminalSession::cb_sb_pushline,
      /*sb_popline=*/&TerminalSession::cb_sb_popline,
      /*sb_clear=*/&TerminalSession::cb_sb_clear,
  };
  vterm_screen_set_callbacks(screen_, &kScreenCbs, this);
  vterm_screen_set_damage_merge(screen_, VTERM_DAMAGE_SCROLL);
  vterm_screen_enable_altscreen(screen_, 1);
  vterm_screen_enable_reflow(screen_, true);
  vterm_screen_reset(screen_, 1);
  apply_palette_locked();

  cursor_pos_ = {0, 0};
  cursor_visible_ = true;
  cursor_shape_ = VTERM_PROP_CURSORSHAPE_BLOCK;
  alt_screen_ = false;
}

void TerminalSession::destroy_vterm_locked() {
  if (vt_) {
    vterm_free(vt_);
    vt_ = nullptr;
    screen_ = nullptr;
    state_ = nullptr;
  }
}

void TerminalSession::apply_palette_locked() {
  if (!screen_ || !state_) return;
  VTermColor fg{}, bg{};
  vterm_color_rgb(&fg, palette_.fg.r, palette_.fg.g, palette_.fg.b);
  vterm_color_rgb(&bg, palette_.bg.r, palette_.bg.g, palette_.bg.b);
  vterm_screen_set_default_colors(screen_, &fg, &bg);
  for (int i = 0; i < 16; ++i) {
    VTermColor c{};
    vterm_color_rgb(&c, palette_.ansi[i].r, palette_.ansi[i].g, palette_.ansi[i].b);
    vterm_state_set_palette_color(state_, i, &c);
  }
}

bool TerminalSession::start(const TerminalStartOptions& opts) {
  std::lock_guard<std::mutex> lock(mu_);
  stop_process_locked();

  rows_ = std::max(2, opts.rows);
  cols_ = std::max(4, opts.cols);
  max_scrollback_ = opts.max_scrollback;
  cwd_ = opts.cwd;
  shell_ = opts.shell.empty() ? resolve_default_shell() : opts.shell;
  args_ = opts.args;
  scrollback_.clear();
  exited_ = false;
  exit_code_ = 0;
  title_.clear();
  pending_title_.clear();

  init_vterm_locked(rows_, cols_);

  struct winsize ws {};
  ws.ws_row = static_cast<unsigned short>(rows_);
  ws.ws_col = static_cast<unsigned short>(cols_);

  int master = -1;
  int slave = -1;
  if (openpty(&master, &slave, nullptr, nullptr, &ws) != 0) {
    return false;
  }

  // Ensure master fd does not leak across future forks and is non-blocking.
  int flags = fcntl(master, F_GETFL, 0);
  if (flags >= 0) fcntl(master, F_SETFL, flags | O_NONBLOCK);
  int fdflags = fcntl(master, F_GETFD, 0);
  if (fdflags >= 0) fcntl(master, F_SETFD, fdflags | FD_CLOEXEC);

  pid_t pid = fork();
  if (pid < 0) {
    close(master);
    close(slave);
    return false;
  }

  if (pid == 0) {
    // Child process: own session + controlling TTY.
    close(master);
    setsid();
    ioctl(slave, TIOCSCTTY, 0);

    dup2(slave, STDIN_FILENO);
    dup2(slave, STDOUT_FILENO);
    dup2(slave, STDERR_FILENO);
    if (slave > STDERR_FILENO) close(slave);

    // Close inherited extra file descriptors cleanly.
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 4096) max_fd = 1024;
    for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) {
      close(fd);
    }

    // Restore default signals for interactive shell behavior.
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGTTIN, SIG_DFL);
    signal(SIGTTOU, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);

    if (!cwd_.empty()) {
      if (chdir(cwd_.c_str()) != 0) {
        // Fall back to current directory if requested cwd is missing.
      }
    }

    setenv("TERM", "xterm-256color", 1);
    setenv("COLORTERM", "truecolor", 1);
    setenv("TERM_PROGRAM", "cppsh-ade", 1);

    std::vector<char*> argv;
    argv.reserve(args_.size() + 2);
    argv.push_back(const_cast<char*>(shell_.c_str()));
    for (const auto& a : args_) {
      argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    execvp(shell_.c_str(), argv.data());
    _exit(127);
  }

  close(slave);
  master_fd_ = master;
  child_pid_ = static_cast<int>(pid);
  // pidfd becomes readable as soon as the child exits (even before PTY EOF if a
  // grandchild inherited the slave fds).
  pid_fd_ = pidfd_open(pid, 0);
  return true;
}

bool TerminalSession::restart(const std::string& cwd) {
  TerminalStartOptions opts;
  std::function<void(int)> view_cb;
  {
    std::lock_guard<std::mutex> lock(mu_);
    opts.cwd = cwd.empty() ? cwd_ : cwd;
    opts.shell = shell_;
    opts.args = args_;
    opts.rows = rows_;
    opts.cols = cols_;
    opts.max_scrollback = max_scrollback_;
  }
  bool ok = start(opts);
  if (ok) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      view_cb = view_callback_;
    }
    if (view_cb) view_cb(0);
  }
  return ok;
}

void TerminalSession::stop_process_locked() {
  if (master_fd_ >= 0) {
    close(master_fd_);
    master_fd_ = -1;
  }
  if (child_pid_ > 0) {
    pid_t pid = static_cast<pid_t>(child_pid_);
    kill(-pid, SIGHUP);
    kill(pid, SIGHUP);

    // Brief non-blocking wait so responsive shells exit cleanly.
    int status = 0;
    bool reaped = false;
    for (int i = 0; i < 16; ++i) {
      pid_t r = waitpid(pid, &status, WNOHANG);
      if (r == pid || r < 0) {
        reaped = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!reaped) {
      kill(-pid, SIGTERM);
      kill(pid, SIGTERM);
      for (int i = 0; i < 10; ++i) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || r < 0) {
          reaped = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
    }
    if (!reaped) {
      kill(-pid, SIGKILL);
      kill(pid, SIGKILL);
      waitpid(pid, &status, 0);
    }
    child_pid_ = -1;
  }
  if (pid_fd_ >= 0) {
    close(pid_fd_);
    pid_fd_ = -1;
  }
}

void TerminalSession::stop() {
  std::lock_guard<std::mutex> lock(mu_);
  stop_process_locked();
}

void TerminalSession::set_callbacks(TerminalCallbacks callbacks) {
  std::lock_guard<std::mutex> lock(mu_);
  callbacks_ = std::move(callbacks);
}

void TerminalSession::set_view_callback(std::function<void(int scrollback_delta)> cb) {
  std::lock_guard<std::mutex> lock(mu_);
  view_callback_ = std::move(cb);
}

void TerminalSession::set_palette(const TerminalPalette& palette) {
  TerminalCallbacks cbs;
  std::function<void(int)> view_cb;
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (palette_ != palette) {
      palette_ = palette;
      apply_palette_locked();
      changed = true;
      cbs = callbacks_;
      view_cb = view_callback_;
    }
  }
  if (changed) {
    if (cbs.on_damage) cbs.on_damage();
    if (view_cb) view_cb(0);
  }
}

int TerminalSession::master_fd() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return master_fd_;
}

int TerminalSession::pid_fd() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return pid_fd_;
}

bool TerminalSession::is_running() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return master_fd_ >= 0 && child_pid_ > 0 && !exited_;
}

bool TerminalSession::has_exited() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return exited_;
}

int TerminalSession::exit_code() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return exit_code_;
}

std::string TerminalSession::cwd() const {
  std::lock_guard<std::mutex> lock(mu_);
  return cwd_;
}

std::string TerminalSession::title() const {
  std::lock_guard<std::mutex> lock(mu_);
  return title_;
}

void TerminalSession::reap_child_locked(bool block) {
  if (child_pid_ <= 0) return;
  int status = 0;
  pid_t r = waitpid(static_cast<pid_t>(child_pid_), &status, block ? 0 : WNOHANG);
  if (r == static_cast<pid_t>(child_pid_)) {
    child_pid_ = -1;
    if (pid_fd_ >= 0) {
      close(pid_fd_);
      pid_fd_ = -1;
    }
    if (WIFEXITED(status)) {
      exit_code_ = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
      exit_code_ = 128 + WTERMSIG(status);
    } else {
      exit_code_ = 0;
    }
    if (!exited_) {
      exited_ = true;
      exit_changed_flag_ = true;
      dirty_flag_ = true;
    }
  } else if (r < 0 && errno == ECHILD) {
    child_pid_ = -1;
    if (pid_fd_ >= 0) {
      close(pid_fd_);
      pid_fd_ = -1;
    }
    if (!exited_) {
      exited_ = true;
      exit_changed_flag_ = true;
      dirty_flag_ = true;
    }
  }
}

bool TerminalSession::read_available() {
  TerminalCallbacks cbs;
  std::function<void(int)> view_cb;
  bool dirty = false;
  bool title_changed = false;
  bool bell = false;
  bool exited_now = false;
  int sb_delta = 0;
  std::string new_title;
  int code = 0;

  {
    std::lock_guard<std::mutex> lock(mu_);
    dirty_flag_ = false;
    title_changed_flag_ = false;
    bell_flag_ = false;
    exit_changed_flag_ = false;
    const int prev_sb = alt_screen_ ? 0 : static_cast<int>(scrollback_.size());

    if (master_fd_ >= 0) {
      char buf[16384];
      for (int iter = 0; iter < 32; ++iter) {
        ssize_t n = read(master_fd_, buf, sizeof(buf));
        if (n > 0) {
          if (vt_) {
            vterm_input_write(vt_, buf, static_cast<size_t>(n));
            if (screen_) vterm_screen_flush_damage(screen_);
          }
          dirty_flag_ = true;
        } else if (n == 0) {
          close(master_fd_);
          master_fd_ = -1;
          dirty_flag_ = true;
          break;
        } else {
          if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
          }
          if (errno == EINTR) continue;
          // EIO on Linux PTY master means slave side closed. Child termination
          // is reaped non-blockingly below or once pid_fd_ becomes readable.
          close(master_fd_);
          master_fd_ = -1;
          dirty_flag_ = true;
          break;
        }
      }
    }

    if (child_pid_ > 0) {
      reap_child_locked(/*block=*/false);
    }

    const int new_sb = alt_screen_ ? 0 : static_cast<int>(scrollback_.size());
    sb_delta = std::max(0, new_sb - prev_sb);
    dirty = dirty_flag_;
    title_changed = title_changed_flag_;
    bell = bell_flag_;
    exited_now = exit_changed_flag_;
    if (title_changed) new_title = title_;
    code = exit_code_;
    cbs = callbacks_;
    view_cb = view_callback_;
  }

  if (dirty) {
    if (cbs.on_damage) cbs.on_damage();
    if (view_cb) view_cb(sb_delta);
  }
  if (title_changed && cbs.on_title) cbs.on_title(new_title);
  if (bell && cbs.on_bell) cbs.on_bell();
  if (exited_now && cbs.on_exit) cbs.on_exit(code);
  return dirty || exited_now;
}

void TerminalSession::write_fd_locked(const char* data, size_t len) {
  if (master_fd_ < 0 || !data || len == 0) return;
  size_t off = 0;
  int retries = 0;
  while (off < len && retries < 8) {
    ssize_t n = write(master_fd_, data + off, len - off);
    if (n > 0) {
      off += static_cast<size_t>(n);
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      ++retries;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } else {
      break;
    }
  }
}

void TerminalSession::write_bytes(std::string_view bytes) {
  std::lock_guard<std::mutex> lock(mu_);
  write_fd_locked(bytes.data(), bytes.size());
}

void TerminalSession::send_key(VTermKey key, VTermModifier mod) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!vt_ || master_fd_ < 0) return;
  vterm_keyboard_key(vt_, key, mod);
}

void TerminalSession::send_unichar(uint32_t codepoint, VTermModifier mod) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!vt_ || master_fd_ < 0) return;
  vterm_keyboard_unichar(vt_, codepoint, mod);
}

void TerminalSession::send_paste(std::string_view utf8) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!vt_ || master_fd_ < 0 || utf8.empty()) return;
  vterm_keyboard_start_paste(vt_);
  // Normalize CRLF/LF to CR for interactive terminals.
  std::string normalized;
  normalized.reserve(utf8.size());
  for (size_t i = 0; i < utf8.size(); ++i) {
    if (utf8[i] == '\r') {
      normalized.push_back('\r');
      if (i + 1 < utf8.size() && utf8[i + 1] == '\n') ++i;
    } else if (utf8[i] == '\n') {
      normalized.push_back('\r');
    } else {
      normalized.push_back(utf8[i]);
    }
  }
  write_fd_locked(normalized.data(), normalized.size());
  vterm_keyboard_end_paste(vt_);
}

void TerminalSession::send_focus(bool focused) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!state_ || master_fd_ < 0) return;
  if (focused) {
    vterm_state_focus_in(state_);
  } else {
    vterm_state_focus_out(state_);
  }
}

void TerminalSession::resize(int rows, int cols) {
  rows = std::max(2, std::min(rows, 500));
  cols = std::max(4, std::min(cols, 500));

  TerminalCallbacks cbs;
  std::function<void(int)> view_cb;
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (rows == rows_ && cols == cols_) return;
    rows_ = rows;
    cols_ = cols;
    if (vt_) {
      vterm_set_size(vt_, rows_, cols_);
      if (screen_) vterm_screen_flush_damage(screen_);
    }
    if (master_fd_ >= 0) {
      struct winsize ws {};
      ws.ws_row = static_cast<unsigned short>(rows_);
      ws.ws_col = static_cast<unsigned short>(cols_);
      ioctl(master_fd_, TIOCSWINSZ, &ws);
    }
    changed = true;
    cbs = callbacks_;
    view_cb = view_callback_;
  }
  if (changed) {
    if (cbs.on_damage) cbs.on_damage();
    if (view_cb) view_cb(0);
  }
}

void TerminalSession::clear_scrollback() {
  TerminalCallbacks cbs;
  std::function<void(int)> view_cb;
  {
    std::lock_guard<std::mutex> lock(mu_);
    scrollback_.clear();
    if (master_fd_ >= 0) {
      // Send Ctrl+L so interactive shells redraw the prompt cleanly at top.
      const char ff = 0x0c;
      write_fd_locked(&ff, 1);
    } else if (screen_) {
      vterm_screen_reset(screen_, 0);
    }
    cbs = callbacks_;
    view_cb = view_callback_;
  }
  if (cbs.on_damage) cbs.on_damage();
  if (view_cb) view_cb(0);
}

TerminalCell TerminalSession::convert_cell_locked(const VTermScreenCell& raw) const {
  TerminalCell out;
  for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL; ++i) {
    out.chars[i] = raw.chars[i];
  }
  out.width = static_cast<uint8_t>(std::max(0, static_cast<int>(raw.width)));
  out.bold = raw.attrs.bold != 0;
  out.italic = raw.attrs.italic != 0;
  out.underline = raw.attrs.underline != VTERM_UNDERLINE_OFF;
  out.strike = raw.attrs.strike != 0;
  out.conceal = raw.attrs.conceal != 0;

  bool def_fg = VTERM_COLOR_IS_DEFAULT_FG(&raw.fg);
  bool def_bg = VTERM_COLOR_IS_DEFAULT_BG(&raw.bg);

  if (def_fg) {
    out.fg = palette_.fg;
  } else {
    VTermColor c = raw.fg;
    if (screen_) vterm_screen_convert_color_to_rgb(screen_, &c);
    out.fg = TerminalRgb{c.rgb.red, c.rgb.green, c.rgb.blue};
  }

  if (def_bg) {
    out.bg = palette_.bg;
    out.default_bg = true;
  } else {
    VTermColor c = raw.bg;
    if (screen_) vterm_screen_convert_color_to_rgb(screen_, &c);
    out.bg = TerminalRgb{c.rgb.red, c.rgb.green, c.rgb.blue};
    out.default_bg = false;
  }

  if (raw.attrs.reverse) {
    std::swap(out.fg, out.bg);
    out.default_bg = false;
  }
  return out;
}

void TerminalSession::snapshot_viewport(int scroll_offset, TerminalViewportSnapshot& out) const {
  std::lock_guard<std::mutex> lock(mu_);
  out.rows = rows_;
  out.cols = cols_;
  out.alt_screen = alt_screen_;
  out.scrollback_lines = alt_screen_ ? 0 : static_cast<int>(scrollback_.size());
  out.scroll_offset = std::clamp(scroll_offset, 0, out.scrollback_lines);
  out.cursor_row = cursor_pos_.row;
  out.cursor_col = cursor_pos_.col;
  out.cursor_visible = cursor_visible_ && (out.scroll_offset == 0);
  out.cursor_shape = cursor_shape_;
  out.exited = exited_;
  out.exit_code = exit_code_;
  out.title = title_;
  out.palette = palette_;

  out.lines.resize(static_cast<size_t>(rows_));
  const int sb_count = out.scrollback_lines;
  const int top_abs = sb_count - out.scroll_offset;

  for (int r = 0; r < rows_; ++r) {
    const int abs_r = top_abs + r;
    auto& dst_row = out.lines[static_cast<size_t>(r)];
    dst_row.cells.resize(static_cast<size_t>(cols_));

    if (abs_r < sb_count) {
      const auto& sb_row = scrollback_[static_cast<size_t>(abs_r)];
      const int copy_cols = std::min(cols_, static_cast<int>(sb_row.cells.size()));
      for (int c = 0; c < copy_cols; ++c) {
        dst_row.cells[static_cast<size_t>(c)] = sb_row.cells[static_cast<size_t>(c)];
      }
      for (int c = copy_cols; c < cols_; ++c) {
        TerminalCell blank;
        blank.fg = palette_.fg;
        blank.bg = palette_.bg;
        blank.default_bg = true;
        dst_row.cells[static_cast<size_t>(c)] = blank;
      }
    } else {
      const int scr_r = abs_r - sb_count;
      for (int c = 0; c < cols_; ++c) {
        VTermScreenCell raw{};
        if (screen_ && scr_r >= 0 && scr_r < rows_) {
          vterm_screen_get_cell(screen_, VTermPos{scr_r, c}, &raw);
          dst_row.cells[static_cast<size_t>(c)] = convert_cell_locked(raw);
        } else {
          TerminalCell blank;
          blank.fg = palette_.fg;
          blank.bg = palette_.bg;
          blank.default_bg = true;
          dst_row.cells[static_cast<size_t>(c)] = blank;
        }
      }
    }
  }
}

std::string TerminalSession::extract_text(int start_abs_row,
                                          int start_col,
                                          int end_abs_row,
                                          int end_col) const {
  std::lock_guard<std::mutex> lock(mu_);
  const int sb_count = alt_screen_ ? 0 : static_cast<int>(scrollback_.size());
  const int total = sb_count + rows_;
  if (total <= 0 || cols_ <= 0) return {};

  if (start_abs_row > end_abs_row || (start_abs_row == end_abs_row && start_col > end_col)) {
    std::swap(start_abs_row, end_abs_row);
    std::swap(start_col, end_col);
  }
  start_abs_row = std::clamp(start_abs_row, 0, total - 1);
  end_abs_row = std::clamp(end_abs_row, 0, total - 1);
  start_col = std::clamp(start_col, 0, cols_ - 1);
  end_col = std::clamp(end_col, 0, cols_ - 1);

  std::string result;
  for (int r = start_abs_row; r <= end_abs_row; ++r) {
    int c0 = (r == start_abs_row) ? start_col : 0;
    int c1 = (r == end_abs_row) ? end_col : (cols_ - 1);
    std::string line;
    for (int c = c0; c <= c1; ++c) {
      TerminalCell cell;
      if (r < sb_count) {
        const auto& sb_row = scrollback_[static_cast<size_t>(r)];
        if (c < static_cast<int>(sb_row.cells.size())) {
          cell = sb_row.cells[static_cast<size_t>(c)];
        }
      } else if (screen_) {
        VTermScreenCell raw{};
        vterm_screen_get_cell(screen_, VTermPos{r - sb_count, c}, &raw);
        cell = convert_cell_locked(raw);
      }
      if (cell.width == 0) continue;
      if (cell.chars[0] == 0) {
        line.push_back(' ');
      } else {
        line += encode_terminal_cell_utf8(cell);
      }
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
    result += line;
    if (r < end_abs_row) result.push_back('\n');
  }
  return result;
}

int TerminalSession::total_lines() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return (alt_screen_ ? 0 : static_cast<int>(scrollback_.size())) + rows_;
}

int TerminalSession::scrollback_lines() const noexcept {
  std::lock_guard<std::mutex> lock(mu_);
  return alt_screen_ ? 0 : static_cast<int>(scrollback_.size());
}

void TerminalSession::feed_vt_bytes_for_test(std::string_view bytes) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!vt_ || bytes.empty()) return;
  vterm_input_write(vt_, bytes.data(), bytes.size());
  if (screen_) vterm_screen_flush_damage(screen_);
}

// --- libvterm callbacks (called while mu_ is held) ---

void TerminalSession::cb_output(const char* s, size_t len, void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (self) self->write_fd_locked(s, len);
}

int TerminalSession::cb_damage(VTermRect /*rect*/, void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (self) self->dirty_flag_ = true;
  return 1;
}

int TerminalSession::cb_movecursor(VTermPos pos, VTermPos /*oldpos*/, int visible, void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (self) {
    self->cursor_pos_ = pos;
    self->cursor_visible_ = visible != 0;
    self->dirty_flag_ = true;
  }
  return 1;
}

int TerminalSession::cb_settermprop(VTermProp prop, VTermValue* val, void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (!self || !val) return 0;
  switch (prop) {
    case VTERM_PROP_CURSORVISIBLE:
      self->cursor_visible_ = val->boolean != 0;
      self->dirty_flag_ = true;
      return 1;
    case VTERM_PROP_CURSORSHAPE:
      self->cursor_shape_ = val->number;
      self->dirty_flag_ = true;
      return 1;
    case VTERM_PROP_ALTSCREEN:
      self->alt_screen_ = val->boolean != 0;
      self->dirty_flag_ = true;
      return 1;
    case VTERM_PROP_TITLE:
      if (val->string.initial) self->pending_title_.clear();
      if (val->string.str && val->string.len > 0) {
        self->pending_title_.append(val->string.str, val->string.len);
      }
      if (val->string.final) {
        if (self->title_ != self->pending_title_) {
          self->title_ = self->pending_title_;
          self->title_changed_flag_ = true;
        }
      }
      return 1;
    default:
      return 0;
  }
}

int TerminalSession::cb_bell(void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (self) self->bell_flag_ = true;
  return 1;
}

int TerminalSession::cb_sb_pushline(int cols, const VTermScreenCell* cells, void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (!self || !cells || cols <= 0 || self->max_scrollback_ == 0) return 0;
  TerminalRow row;
  row.cells.resize(static_cast<size_t>(cols));
  for (int i = 0; i < cols; ++i) {
    row.cells[static_cast<size_t>(i)] = self->convert_cell_locked(cells[i]);
  }
  self->scrollback_.push_back(std::move(row));
  while (self->scrollback_.size() > self->max_scrollback_) {
    self->scrollback_.pop_front();
  }
  self->dirty_flag_ = true;
  return 1;
}

int TerminalSession::cb_sb_popline(int cols, VTermScreenCell* cells, void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (!self || !cells || cols <= 0 || self->scrollback_.empty()) return 0;
  TerminalRow row = std::move(self->scrollback_.back());
  self->scrollback_.pop_back();
  const int n = std::min(cols, static_cast<int>(row.cells.size()));
  for (int i = 0; i < n; ++i) {
    const auto& src = row.cells[static_cast<size_t>(i)];
    VTermScreenCell dst{};
    for (int k = 0; k < VTERM_MAX_CHARS_PER_CELL; ++k) dst.chars[k] = src.chars[k];
    dst.width = static_cast<char>(src.width);
    dst.attrs.bold = src.bold ? 1u : 0u;
    dst.attrs.italic = src.italic ? 1u : 0u;
    dst.attrs.underline = src.underline ? VTERM_UNDERLINE_SINGLE : VTERM_UNDERLINE_OFF;
    dst.attrs.strike = src.strike ? 1u : 0u;
    dst.attrs.conceal = src.conceal ? 1u : 0u;
    vterm_color_rgb(&dst.fg, src.fg.r, src.fg.g, src.fg.b);
    if (src.default_bg) {
      dst.bg.type = VTERM_COLOR_DEFAULT_BG;
    } else {
      vterm_color_rgb(&dst.bg, src.bg.r, src.bg.g, src.bg.b);
    }
    cells[i] = dst;
  }
  for (int i = n; i < cols; ++i) {
    VTermScreenCell blank{};
    blank.width = 1;
    blank.fg.type = VTERM_COLOR_DEFAULT_FG;
    blank.bg.type = VTERM_COLOR_DEFAULT_BG;
    cells[i] = blank;
  }
  return 1;
}

int TerminalSession::cb_sb_clear(void* user) {
  auto* self = static_cast<TerminalSession*>(user);
  if (!self) return 0;
  self->scrollback_.clear();
  self->dirty_flag_ = true;
  return 1;
}

// --- TerminalManager ---

class TerminalManager::PollerPauseGuard {
 public:
  explicit PollerPauseGuard(TerminalManager& mgr) : mgr_(mgr) {
    std::unique_lock<std::mutex> lock(mgr_.mu_);
    ++mgr_.pause_count_;
    if (mgr_.poller_in_poll_) {
      mgr_.wake_poller();
      mgr_.paused_cv_.wait(lock, [&]() { return !mgr_.poller_in_poll_; });
    }
  }

  ~PollerPauseGuard() {
    {
      std::lock_guard<std::mutex> lock(mgr_.mu_);
      --mgr_.pause_count_;
    }
    mgr_.resume_cv_.notify_all();
    mgr_.wake_poller();
  }

  PollerPauseGuard(const PollerPauseGuard&) = delete;
  PollerPauseGuard& operator=(const PollerPauseGuard&) = delete;

 private:
  TerminalManager& mgr_;
};

TerminalManager::TerminalManager() {
  wake_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

TerminalManager::~TerminalManager() {
  shutdown_all();
  if (wake_fd_ >= 0) {
    ::close(wake_fd_);
    wake_fd_ = -1;
  }
}

void TerminalManager::set_engine(cppsh::Engine* engine) {
  std::lock_guard<std::mutex> lock(mu_);
  engine_ = engine;
}

void TerminalManager::set_event_sink(TerminalEventSink sink) {
  std::lock_guard<std::mutex> lock(mu_);
  event_sink_ = std::move(sink);
}

void TerminalManager::wake_poller() noexcept {
  if (wake_fd_ < 0) return;
  uint64_t one = 1;
  ssize_t r = write(wake_fd_, &one, sizeof(one));
  (void)r;
}

void TerminalManager::ensure_poller_started_locked() {
  if (poller_running_ || wake_fd_ < 0) return;
  poller_stop_ = false;
  poller_running_ = true;
  poller_thread_ = std::thread([this]() { poller_loop(); });
}

void TerminalManager::emit_event(const std::string& event, NativeValue payload) {
  TerminalEventSink sink;
  cppsh::Engine* engine = nullptr;
  {
    std::lock_guard<std::mutex> lock(mu_);
    sink = event_sink_;
    engine = engine_;
  }
  if (sink) {
    sink(event, std::move(payload));
  } else if (engine) {
    engine->emit_host_event("host/terminal", event, std::move(payload));
  }
}

void TerminalManager::attach_session_callbacks(const std::shared_ptr<TerminalSession>& session) {
  if (!session) return;
  const std::string sid = session->id();
  TerminalCallbacks cbs;
  cbs.on_title = [this, sid](const std::string& title) {
    NativeValue::Object ev;
    ev["sessionId"] = NativeValue(sid);
    ev["title"] = NativeValue(title);
    emit_event("title", NativeValue(std::move(ev)));
  };
  cbs.on_exit = [this, sid](int code) {
    NativeValue::Object ev;
    ev["sessionId"] = NativeValue(sid);
    ev["exitCode"] = NativeValue(static_cast<double>(code));
    emit_event("exit", NativeValue(std::move(ev)));
  };
  cbs.on_bell = [this, sid]() {
    NativeValue::Object ev;
    ev["sessionId"] = NativeValue(sid);
    emit_event("bell", NativeValue(std::move(ev)));
  };
  session->set_callbacks(std::move(cbs));
}

void TerminalManager::poller_loop() {
  struct WatchedSession {
    std::shared_ptr<TerminalSession> session;
    int master_idx = -1;
    int pid_idx = -1;
  };

  std::vector<struct pollfd> pfds;
  std::vector<WatchedSession> watched;

  for (;;) {
    pfds.clear();
    watched.clear();
    bool needs_fallback_timeout = false;

    {
      std::unique_lock<std::mutex> lock(mu_);
      resume_cv_.wait(lock, [&]() { return pause_count_ == 0 || poller_stop_; });
      if (poller_stop_) {
        poller_in_poll_ = false;
        paused_cv_.notify_all();
        return;
      }

      struct pollfd wfd {};
      wfd.fd = wake_fd_;
      wfd.events = POLLIN;
      pfds.push_back(wfd);

      watched.reserve(sessions_.size());
      for (const auto& [_, session] : sessions_) {
        if (!session) continue;
        int mfd = session->master_fd();
        int pfd = session->has_exited() ? -1 : session->pid_fd();
        if (!session->has_exited() && pfd < 0) {
          needs_fallback_timeout = true;
        }
        if (mfd < 0 && pfd < 0) continue;

        WatchedSession ws;
        ws.session = session;
        if (mfd >= 0) {
          ws.master_idx = static_cast<int>(pfds.size());
          struct pollfd p {};
          p.fd = mfd;
          p.events = POLLIN | POLLHUP | POLLERR;
          pfds.push_back(p);
        }
        if (pfd >= 0) {
          ws.pid_idx = static_cast<int>(pfds.size());
          struct pollfd p {};
          p.fd = pfd;
          p.events = POLLIN | POLLHUP | POLLERR;
          pfds.push_back(p);
        }
        watched.push_back(std::move(ws));
      }

      poller_in_poll_ = true;
    }

    int timeout_ms = needs_fallback_timeout ? 25 : -1;
    int r = poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout_ms);

    {
      std::lock_guard<std::mutex> lock(mu_);
      poller_in_poll_ = false;
      paused_cv_.notify_all();
      if (poller_stop_) return;
    }

    if (r < 0) {
      if (errno == EINTR) continue;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      continue;
    }

    if ((pfds[0].revents & POLLIN) != 0) {
      uint64_t val = 0;
      while (read(wake_fd_, &val, sizeof(val)) > 0) {}
    }

    for (const auto& ws : watched) {
      bool ready = false;
      if (ws.master_idx >= 0 && pfds[static_cast<size_t>(ws.master_idx)].revents != 0) {
        ready = true;
      }
      if (ws.pid_idx >= 0 && pfds[static_cast<size_t>(ws.pid_idx)].revents != 0) {
        ready = true;
      }
      if (ready || (r == 0 && needs_fallback_timeout)) {
        ws.session->read_available();
      }
    }
  }
}

std::shared_ptr<TerminalSession> TerminalManager::get_or_create(const std::string& session_id,
                                                                const TerminalStartOptions& opts,
                                                                bool* created_out) {
  std::shared_ptr<TerminalSession> session;
  bool created = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    ensure_poller_started_locked();
    auto it = sessions_.find(session_id);
    if (it != sessions_.end()) {
      session = it->second;
    } else {
      session = std::make_shared<TerminalSession>(session_id);
      attach_session_callbacks(session);
      sessions_.emplace(session_id, session);
      created = true;
    }
  }
  if (created) {
    session->start(opts);
    wake_poller();
  }
  if (created_out) *created_out = created;
  return session;
}

std::shared_ptr<TerminalSession> TerminalManager::find(const std::string& session_id) const {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = sessions_.find(session_id);
  return it != sessions_.end() ? it->second : nullptr;
}

bool TerminalManager::restart(const std::string& session_id, const std::string& cwd) {
  std::shared_ptr<TerminalSession> session = find(session_id);
  if (!session) return false;
  PollerPauseGuard pause(*this);
  return session->restart(cwd);
}

bool TerminalManager::clear(const std::string& session_id) {
  std::shared_ptr<TerminalSession> session = find(session_id);
  if (!session) return false;
  session->clear_scrollback();
  return true;
}

bool TerminalManager::close(const std::string& session_id) {
  std::shared_ptr<TerminalSession> session;
  {
    PollerPauseGuard pause(*this);
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto it = sessions_.find(session_id);
      if (it == sessions_.end()) return false;
      session = std::move(it->second);
      sessions_.erase(it);
    }
    if (session) {
      session->set_callbacks({});
      session->set_view_callback({});
      session->stop();
    }
  }
  return true;
}

std::vector<std::string> TerminalManager::list_ids() const {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<std::string> out;
  out.reserve(sessions_.size());
  for (const auto& [id, _] : sessions_) out.push_back(id);
  return out;
}

void TerminalManager::shutdown_all() {
  std::thread to_join;
  {
    std::lock_guard<std::mutex> lock(mu_);
    poller_stop_ = true;
    if (poller_running_) {
      poller_running_ = false;
      to_join = std::move(poller_thread_);
    }
  }
  resume_cv_.notify_all();
  wake_poller();
  if (to_join.joinable()) {
    to_join.join();
  }

  std::unordered_map<std::string, std::shared_ptr<TerminalSession>> drained;
  {
    std::lock_guard<std::mutex> lock(mu_);
    drained.swap(sessions_);
  }
  for (auto& [_, session] : drained) {
    if (session) {
      session->set_callbacks({});
      session->set_view_callback({});
      session->stop();
    }
  }
}

void register_host_terminal(NativeRegistry& registry, std::shared_ptr<TerminalManager> manager) {
  auto mod = registry.module("host/terminal");

  mod.fn("available", [](std::span<const NativeValue>) -> NativeValue {
    return NativeValue(true);
  });

  mod.fn("list", [manager](std::span<const NativeValue>) -> NativeValue {
    NativeValue::Array arr;
    for (const auto& id : manager->list_ids()) {
      arr.emplace_back(id);
    }
    return NativeValue(std::move(arr));
  });

  mod.fn("close", [manager](std::span<const NativeValue> args) -> NativeValue {
    if (args.empty() || !args[0].is_string()) return NativeValue(false);
    return NativeValue(manager->close(args[0].as_string()));
  });

  mod.fn("write", [manager](std::span<const NativeValue> args) -> NativeValue {
    if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
      return NativeValue(false);
    }
    if (auto s = manager->find(args[0].as_string())) {
      s->write_bytes(args[1].as_string());
      return NativeValue(true);
    }
    return NativeValue(false);
  });

  mod.fn("clear", [manager](std::span<const NativeValue> args) -> NativeValue {
    if (args.empty() || !args[0].is_string()) return NativeValue(false);
    return NativeValue(manager->clear(args[0].as_string()));
  });

  mod.fn("restart", [manager](std::span<const NativeValue> args) -> NativeValue {
    if (args.empty() || !args[0].is_string()) return NativeValue(false);
    std::string cwd;
    if (args.size() >= 2 && args[1].is_string()) cwd = args[1].as_string();
    return NativeValue(manager->restart(args[0].as_string(), cwd));
  });
}

}  // namespace cppsh::ade
