#include "terminal_widget.hpp"

#include <gdk/gdkkeysyms.h>
#include <glib-unix.h>
#include <gtk/gtk.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>

namespace cppsh::ade {

namespace {

constexpr double kPadX = 10.0;
constexpr double kPadY = 8.0;

struct CellCoord {
  int abs_row = 0;
  int col = 0;
};

struct TermWidgetState : std::enable_shared_from_this<TermWidgetState> {
  std::shared_ptr<TerminalManager> manager;
  std::function<void(cppsh::NativeValue)> emit_event;

  GtkWidget* area = nullptr;
  GWeakRef area_ref{};

  std::shared_ptr<TerminalSession> session;
  std::string session_id;
  std::string cwd;
  int last_restart_nonce = 0;
  int last_clear_nonce = 0;

  guint fd_watch_id = 0;
  int watched_fd = -1;

  std::string font_family = "monospace";
  double font_size = 12.5;
  PangoFontDescription* font_desc = nullptr;
  double cell_w = 8.0;
  double cell_h = 17.0;
  bool metrics_dirty = true;

  TerminalPalette palette;
  int scroll_offset = 0;
  int last_rows = 24;
  int last_cols = 80;
  bool has_focus = false;

  // Selection in absolute row coordinates (0 .. scrollback_lines + rows - 1)
  bool selecting = false;
  bool has_selection = false;
  CellCoord sel_anchor{};
  CellCoord sel_focus{};

  // Reusable snapshot buffer (main-thread only)
  TerminalViewportSnapshot snap;

  // Context menu popover
  GtkWidget* ctx_popover = nullptr;

  ~TermWidgetState() {
    detach_fd_watch();
    if (session) {
      session->set_callbacks({});
    }
    if (font_desc) {
      pango_font_description_free(font_desc);
      font_desc = nullptr;
    }
    g_weak_ref_clear(&area_ref);
  }

  void queue_draw() {
    if (auto* w = static_cast<GtkWidget*>(g_weak_ref_get(&area_ref))) {
      gtk_widget_queue_draw(w);
      g_object_unref(w);
    }
  }

  void detach_fd_watch() {
    if (fd_watch_id != 0) {
      g_source_remove(fd_watch_id);
      fd_watch_id = 0;
    }
    watched_fd = -1;
  }

  void attach_fd_watch() {
    if (!session) {
      detach_fd_watch();
      return;
    }
    int fd = session->master_fd();
    if (fd == watched_fd && fd_watch_id != 0) return;
    detach_fd_watch();
    if (fd < 0) return;

    watched_fd = fd;
    auto* weak = new std::weak_ptr<TermWidgetState>(weak_from_this());
    fd_watch_id = g_unix_fd_add_full(
        G_PRIORITY_DEFAULT,
        fd,
        static_cast<GIOCondition>(G_IO_IN | G_IO_HUP | G_IO_ERR),
        [](gint /*fd*/, GIOCondition /*cond*/, gpointer data) -> gboolean {
          auto* w = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          auto st = w ? w->lock() : nullptr;
          if (!st || !st->session) return G_SOURCE_REMOVE;
          int prev_sb = st->session->scrollback_lines();
          st->session->read_available();
          int new_sb = st->session->scrollback_lines();
          if (st->scroll_offset > 0 && new_sb > prev_sb) {
            st->scroll_offset = std::min(new_sb, st->scroll_offset + (new_sb - prev_sb));
          }
          st->queue_draw();
          if (st->session->master_fd() < 0) {
            st->fd_watch_id = 0;
            st->watched_fd = -1;
            return G_SOURCE_REMOVE;
          }
          return G_SOURCE_CONTINUE;
        },
        weak,
        [](gpointer data) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); });
  }

  void ensure_font_metrics(GtkWidget* widget) {
    if (!metrics_dirty && font_desc) return;
    if (font_desc) {
      pango_font_description_free(font_desc);
      font_desc = nullptr;
    }
    std::string spec = font_family + " " + std::to_string(font_size);
    font_desc = pango_font_description_from_string(spec.c_str());
    pango_font_description_set_size(font_desc, static_cast<int>(std::round(font_size * PANGO_SCALE)));

    PangoContext* ctx = gtk_widget_get_pango_context(widget);
    if (ctx) {
      PangoLayout* layout = pango_layout_new(ctx);
      pango_layout_set_font_description(layout, font_desc);
      pango_layout_set_text(layout, "MMMMMMMMMM", 10);
      int pw = 0, ph = 0;
      pango_layout_get_pixel_size(layout, &pw, &ph);
      g_object_unref(layout);
      if (pw > 0) cell_w = std::max(4.0, static_cast<double>(pw) / 10.0);
      if (ph > 0) cell_h = std::max(10.0, static_cast<double>(ph) + 2.0);
    }
    metrics_dirty = false;
  }

  void sync_grid_size(GtkWidget* widget, int pixel_w, int pixel_h) {
    ensure_font_metrics(widget);
    double avail_w = std::max(cell_w * 4.0, static_cast<double>(pixel_w) - 2.0 * kPadX);
    double avail_h = std::max(cell_h * 2.0, static_cast<double>(pixel_h) - 2.0 * kPadY);
    int cols = std::max(4, static_cast<int>(std::floor(avail_w / cell_w)));
    int rows = std::max(2, static_cast<int>(std::floor(avail_h / cell_h)));
    last_rows = rows;
    last_cols = cols;
    if (session) {
      session->resize(rows, cols);
    }
  }

  void emit_simple(const std::string& type, cppsh::NativeValue::Object extra = {}) {
    if (!emit_event) return;
    extra["type"] = cppsh::NativeValue(type);
    extra["sessionId"] = cppsh::NativeValue(session_id);
    emit_event(cppsh::NativeValue(std::move(extra)));
  }

  void bind_session(const std::string& new_id, const std::string& new_cwd) {
    if (session && session_id == new_id) {
      if (!new_cwd.empty()) cwd = new_cwd;
      session->set_palette(palette);
      attach_fd_watch();
      return;
    }

    if (session) {
      session->set_callbacks({});
    }
    detach_fd_watch();

    session_id = new_id;
    cwd = new_cwd;
    scroll_offset = 0;
    has_selection = false;
    selecting = false;

    TerminalStartOptions opts;
    opts.cwd = cwd;
    opts.rows = last_rows;
    opts.cols = last_cols;

    bool created = false;
    session = manager->get_or_create(session_id, opts, &created);
    if (!session) return;

    session->set_palette(palette);
    session->resize(last_rows, last_cols);

    std::weak_ptr<TermWidgetState> weak = weak_from_this();
    TerminalCallbacks cbs;
    cbs.on_damage = [weak]() {
      auto* w = new std::weak_ptr<TermWidgetState>(weak);
      g_idle_add_full(
          G_PRIORITY_HIGH_IDLE,
          [](gpointer data) -> gboolean {
            auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
            if (auto st = wp ? wp->lock() : nullptr) st->queue_draw();
            return G_SOURCE_REMOVE;
          },
          w,
          [](gpointer data) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); });
    };
    cbs.on_title = [weak](const std::string& title) {
      struct Box {
        std::weak_ptr<TermWidgetState> wp;
        std::string title;
      };
      auto* box = new Box{weak, title};
      g_idle_add_full(
          G_PRIORITY_DEFAULT_IDLE,
          [](gpointer data) -> gboolean {
            auto* b = static_cast<Box*>(data);
            if (auto st = b->wp.lock()) {
              cppsh::NativeValue::Object ev;
              ev["title"] = cppsh::NativeValue(b->title);
              st->emit_simple("title", std::move(ev));
            }
            return G_SOURCE_REMOVE;
          },
          box,
          [](gpointer data) { delete static_cast<Box*>(data); });
    };
    cbs.on_exit = [weak](int code) {
      struct Box {
        std::weak_ptr<TermWidgetState> wp;
        int code;
      };
      auto* box = new Box{weak, code};
      g_idle_add_full(
          G_PRIORITY_DEFAULT_IDLE,
          [](gpointer data) -> gboolean {
            auto* b = static_cast<Box*>(data);
            if (auto st = b->wp.lock()) {
              cppsh::NativeValue::Object ev;
              ev["exitCode"] = cppsh::NativeValue(static_cast<double>(b->code));
              st->emit_simple("exit", std::move(ev));
              st->queue_draw();
            }
            return G_SOURCE_REMOVE;
          },
          box,
          [](gpointer data) { delete static_cast<Box*>(data); });
    };
    cbs.on_bell = [weak]() {
      auto* w = new std::weak_ptr<TermWidgetState>(weak);
      g_idle_add_full(
          G_PRIORITY_DEFAULT_IDLE,
          [](gpointer data) -> gboolean {
            auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
            if (auto st = wp ? wp->lock() : nullptr) {
              st->emit_simple("bell");
            }
            return G_SOURCE_REMOVE;
          },
          w,
          [](gpointer data) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); });
    };
    session->set_callbacks(std::move(cbs));

    // Drain any output buffered while detached.
    session->read_available();
    attach_fd_watch();

    if (!created) {
      // Sync existing title/exit status to newly attached view.
      std::string t = session->title();
      if (!t.empty()) {
        cppsh::NativeValue::Object ev;
        ev["title"] = cppsh::NativeValue(std::move(t));
        emit_simple("title", std::move(ev));
      }
      if (session->has_exited()) {
        cppsh::NativeValue::Object ev;
        ev["exitCode"] = cppsh::NativeValue(static_cast<double>(session->exit_code()));
        emit_simple("exit", std::move(ev));
      }
    }
    queue_draw();
  }

  CellCoord pixel_to_cell(double x, double y) const {
    int col = static_cast<int>(std::floor((x - kPadX) / std::max(1.0, cell_w)));
    int row = static_cast<int>(std::floor((y - kPadY) / std::max(1.0, cell_h)));
    col = std::clamp(col, 0, std::max(0, snap.cols - 1));
    row = std::clamp(row, 0, std::max(0, snap.rows - 1));
    int top_abs = snap.scrollback_lines - snap.scroll_offset;
    return CellCoord{top_abs + row, col};
  }

  bool is_cell_selected(int abs_row, int col) const {
    if (!has_selection) return false;
    CellCoord a = sel_anchor;
    CellCoord b = sel_focus;
    if (a.abs_row > b.abs_row || (a.abs_row == b.abs_row && a.col > b.col)) {
      std::swap(a, b);
    }
    if (abs_row < a.abs_row || abs_row > b.abs_row) return false;
    if (a.abs_row == b.abs_row) return col >= a.col && col <= b.col;
    if (abs_row == a.abs_row) return col >= a.col;
    if (abs_row == b.abs_row) return col <= b.col;
    return true;
  }

  void copy_selection() {
    if (!has_selection || !session) return;
    std::string text = session->extract_text(
        sel_anchor.abs_row, sel_anchor.col, sel_focus.abs_row, sel_focus.col);
    if (text.empty()) return;
    if (auto* w = static_cast<GtkWidget*>(g_weak_ref_get(&area_ref))) {
      if (GdkDisplay* disp = gtk_widget_get_display(w)) {
        if (GdkClipboard* cb = gdk_display_get_clipboard(disp)) {
          gdk_clipboard_set_text(cb, text.c_str());
        }
      }
      g_object_unref(w);
    }
  }

  void paste_clipboard() {
    if (!session) return;
    auto* w = static_cast<GtkWidget*>(g_weak_ref_get(&area_ref));
    if (!w) return;
    GdkDisplay* disp = gtk_widget_get_display(w);
    GdkClipboard* cb = disp ? gdk_display_get_clipboard(disp) : nullptr;
    g_object_unref(w);
    if (!cb) return;

    auto* weak = new std::weak_ptr<TermWidgetState>(weak_from_this());
    gdk_clipboard_read_text_async(
        cb,
        nullptr,
        [](GObject* source, GAsyncResult* res, gpointer data) {
          std::unique_ptr<std::weak_ptr<TermWidgetState>> wp(
              static_cast<std::weak_ptr<TermWidgetState>*>(data));
          GError* err = nullptr;
          char* txt = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, &err);
          if (err) g_error_free(err);
          if (!txt) return;
          if (auto st = wp->lock()) {
            if (st->session) {
              st->scroll_offset = 0;
              st->session->send_paste(txt);
              st->queue_draw();
            }
          }
          g_free(txt);
        },
        weak);
  }
};

void set_cairo_rgb(cairo_t* cr, TerminalRgb c, double alpha = 1.0) {
  cairo_set_source_rgba(cr,
                        static_cast<double>(c.r) / 255.0,
                        static_cast<double>(c.g) / 255.0,
                        static_cast<double>(c.b) / 255.0,
                        alpha);
}

void draw_terminal(GtkDrawingArea* area, cairo_t* cr, int width, int height, gpointer user_data) {
  auto* holder = static_cast<std::shared_ptr<TermWidgetState>*>(user_data);
  if (!holder || !*holder) return;
  auto& st = **holder;

  st.ensure_font_metrics(GTK_WIDGET(area));

  if (!st.session) {
    set_cairo_rgb(cr, st.palette.bg);
    cairo_paint(cr);
    return;
  }

  st.session->snapshot_viewport(st.scroll_offset, st.snap);
  st.scroll_offset = st.snap.scroll_offset;

  // Background fill
  set_cairo_rgb(cr, st.snap.palette.bg);
  cairo_rectangle(cr, 0, 0, width, height);
  cairo_fill(cr);

  PangoLayout* layout = pango_cairo_create_layout(cr);
  pango_layout_set_font_description(layout, st.font_desc);

  const int rows = st.snap.rows;
  const int cols = st.snap.cols;
  const int top_abs = st.snap.scrollback_lines - st.snap.scroll_offset;

  for (int r = 0; r < rows && r < static_cast<int>(st.snap.lines.size()); ++r) {
    const auto& row_cells = st.snap.lines[static_cast<size_t>(r)].cells;
    const double y = kPadY + static_cast<double>(r) * st.cell_h;
    const int abs_r = top_abs + r;

    // 1. Background + selection rectangles (batched horizontally)
    int c = 0;
    while (c < cols && c < static_cast<int>(row_cells.size())) {
      const auto& cell = row_cells[static_cast<size_t>(c)];
      bool sel = st.is_cell_selected(abs_r, c);
      if (cell.default_bg && !sel) {
        ++c;
        continue;
      }
      TerminalRgb bg = sel ? st.snap.palette.selection_bg : cell.bg;
      int run_end = c + 1;
      while (run_end < cols && run_end < static_cast<int>(row_cells.size())) {
        bool nsel = st.is_cell_selected(abs_r, run_end);
        const auto& ncell = row_cells[static_cast<size_t>(run_end)];
        if (ncell.default_bg && !nsel) break;
        TerminalRgb nbg = nsel ? st.snap.palette.selection_bg : ncell.bg;
        if (!(nbg == bg)) break;
        ++run_end;
      }
      set_cairo_rgb(cr, bg);
      cairo_rectangle(cr,
                      kPadX + static_cast<double>(c) * st.cell_w,
                      y,
                      static_cast<double>(run_end - c) * st.cell_w,
                      st.cell_h);
      cairo_fill(cr);
      c = run_end;
    }

    // 2. Foreground glyph runs (batched by style attributes)
    c = 0;
    while (c < cols && c < static_cast<int>(row_cells.size())) {
      const auto& cell = row_cells[static_cast<size_t>(c)];
      if (cell.width == 0 || cell.conceal || cell.chars[0] == 0 || cell.chars[0] == ' ') {
        ++c;
        continue;
      }
      const TerminalRgb fg = cell.fg;
      const bool bold = cell.bold;
      const bool italic = cell.italic;
      const bool underline = cell.underline;
      const bool strike = cell.strike;

      int start_col = c;
      std::string run_text;
      int run_cols = 0;
      while (c < cols && c < static_cast<int>(row_cells.size())) {
        const auto& cur = row_cells[static_cast<size_t>(c)];
        if (cur.width == 0) {
          ++c;
          continue;
        }
        if (cur.conceal) break;
        if (cur.chars[0] != 0 && cur.chars[0] != ' ') {
          if (!(cur.fg == fg) || cur.bold != bold || cur.italic != italic ||
              cur.underline != underline || cur.strike != strike) {
            break;
          }
          run_text += encode_terminal_cell_utf8(cur);
          int w = std::max<int>(1, cur.width);
          run_cols += w;
          c += w;
        } else {
          // Include single space inside run if next cell shares identical style (keeps runs long)
          if (c + 1 < cols && c + 1 < static_cast<int>(row_cells.size())) {
            const auto& nxt = row_cells[static_cast<size_t>(c + 1)];
            if (!nxt.conceal && nxt.chars[0] != 0 && nxt.chars[0] != ' ' &&
                nxt.fg == fg && nxt.bold == bold && nxt.italic == italic &&
                nxt.underline == underline && nxt.strike == strike && !underline && !strike) {
              run_text.push_back(' ');
              run_cols += 1;
              ++c;
              continue;
            }
          }
          break;
        }
      }

      if (!run_text.empty()) {
        const double x = kPadX + static_cast<double>(start_col) * st.cell_w;
        PangoFontDescription* desc = nullptr;
        if (bold || italic) {
          desc = pango_font_description_copy(st.font_desc);
          if (bold) pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
          if (italic) pango_font_description_set_style(desc, PANGO_STYLE_ITALIC);
          pango_layout_set_font_description(layout, desc);
        } else {
          pango_layout_set_font_description(layout, st.font_desc);
        }

        set_cairo_rgb(cr, fg);
        cairo_move_to(cr, x, y + 1.0);
        pango_layout_set_text(layout, run_text.data(), static_cast<int>(run_text.size()));
        pango_cairo_show_layout(cr, layout);

        if (underline) {
          cairo_rectangle(cr, x, y + st.cell_h - 2.0, static_cast<double>(run_cols) * st.cell_w, 1.0);
          cairo_fill(cr);
        }
        if (strike) {
          cairo_rectangle(cr, x, y + st.cell_h * 0.5, static_cast<double>(run_cols) * st.cell_w, 1.0);
          cairo_fill(cr);
        }
        if (desc) pango_font_description_free(desc);
      }
    }
  }

  // 3. Cursor
  if (st.snap.cursor_visible && !st.snap.exited && st.snap.cursor_row >= 0 &&
      st.snap.cursor_row < rows && st.snap.cursor_col >= 0 && st.snap.cursor_col < cols) {
    const double cx = kPadX + static_cast<double>(st.snap.cursor_col) * st.cell_w;
    const double cy = kPadY + static_cast<double>(st.snap.cursor_row) * st.cell_h;
    set_cairo_rgb(cr, st.snap.palette.cursor, st.has_focus ? 0.85 : 0.45);

    if (st.snap.cursor_shape == VTERM_PROP_CURSORSHAPE_BAR_LEFT) {
      cairo_rectangle(cr, cx, cy, 2.0, st.cell_h);
      cairo_fill(cr);
    } else if (st.snap.cursor_shape == VTERM_PROP_CURSORSHAPE_UNDERLINE) {
      cairo_rectangle(cr, cx, cy + st.cell_h - 2.0, st.cell_w, 2.0);
      cairo_fill(cr);
    } else if (st.has_focus) {
      cairo_rectangle(cr, cx, cy, st.cell_w, st.cell_h);
      cairo_fill(cr);
      // Redraw character underneath block cursor with inverted color for readability
      if (st.snap.cursor_row < static_cast<int>(st.snap.lines.size()) &&
          st.snap.cursor_col <
              static_cast<int>(st.snap.lines[static_cast<size_t>(st.snap.cursor_row)].cells.size())) {
        const auto& cell =
            st.snap.lines[static_cast<size_t>(st.snap.cursor_row)]
                .cells[static_cast<size_t>(st.snap.cursor_col)];
        if (cell.chars[0] != 0 && cell.chars[0] != ' ') {
          std::string ch = encode_terminal_cell_utf8(cell);
          pango_layout_set_font_description(layout, st.font_desc);
          set_cairo_rgb(cr, st.snap.palette.bg);
          cairo_move_to(cr, cx, cy + 1.0);
          pango_layout_set_text(layout, ch.data(), static_cast<int>(ch.size()));
          pango_cairo_show_layout(cr, layout);
        }
      }
    } else {
      cairo_set_line_width(cr, 1.0);
      cairo_rectangle(cr, cx + 0.5, cy + 0.5, st.cell_w - 1.0, st.cell_h - 1.0);
      cairo_stroke(cr);
    }
  }

  // 4. Scrollback thumb indicator when scrolled up
  if (st.snap.scrollback_lines > 0 && st.snap.scroll_offset > 0 && height > 20) {
    double total = static_cast<double>(st.snap.scrollback_lines + rows);
    double thumb_h = std::max(24.0, (static_cast<double>(rows) / total) * static_cast<double>(height - 8));
    double ratio =
        1.0 - (static_cast<double>(st.snap.scroll_offset) / static_cast<double>(st.snap.scrollback_lines));
    double thumb_y = 4.0 + ratio * (static_cast<double>(height - 8) - thumb_h);
    set_cairo_rgb(cr, st.snap.palette.fg, 0.30);
    cairo_rectangle(cr, static_cast<double>(width) - 6.0, thumb_y, 3.5, thumb_h);
    cairo_fill(cr);
  }

  g_object_unref(layout);
}

VTermModifier gdk_mods_to_vterm(GdkModifierType mods) noexcept {
  int out = VTERM_MOD_NONE;
  if (mods & GDK_SHIFT_MASK) out |= VTERM_MOD_SHIFT;
  if (mods & GDK_ALT_MASK) out |= VTERM_MOD_ALT;
  if (mods & GDK_CONTROL_MASK) out |= VTERM_MOD_CTRL;
  return static_cast<VTermModifier>(out);
}

VTermKey gdk_keyval_to_vterm(guint keyval) noexcept {
  switch (keyval) {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
      return VTERM_KEY_ENTER;
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab:
      return VTERM_KEY_TAB;
    case GDK_KEY_BackSpace:
      return VTERM_KEY_BACKSPACE;
    case GDK_KEY_Escape:
      return VTERM_KEY_ESCAPE;
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up:
      return VTERM_KEY_UP;
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down:
      return VTERM_KEY_DOWN;
    case GDK_KEY_Left:
    case GDK_KEY_KP_Left:
      return VTERM_KEY_LEFT;
    case GDK_KEY_Right:
    case GDK_KEY_KP_Right:
      return VTERM_KEY_RIGHT;
    case GDK_KEY_Insert:
    case GDK_KEY_KP_Insert:
      return VTERM_KEY_INS;
    case GDK_KEY_Delete:
    case GDK_KEY_KP_Delete:
      return VTERM_KEY_DEL;
    case GDK_KEY_Home:
    case GDK_KEY_KP_Home:
      return VTERM_KEY_HOME;
    case GDK_KEY_End:
    case GDK_KEY_KP_End:
      return VTERM_KEY_END;
    case GDK_KEY_Page_Up:
    case GDK_KEY_KP_Page_Up:
      return VTERM_KEY_PAGEUP;
    case GDK_KEY_Page_Down:
    case GDK_KEY_KP_Page_Down:
      return VTERM_KEY_PAGEDOWN;
    case GDK_KEY_F1: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(1));
    case GDK_KEY_F2: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(2));
    case GDK_KEY_F3: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(3));
    case GDK_KEY_F4: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(4));
    case GDK_KEY_F5: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(5));
    case GDK_KEY_F6: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(6));
    case GDK_KEY_F7: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(7));
    case GDK_KEY_F8: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(8));
    case GDK_KEY_F9: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(9));
    case GDK_KEY_F10: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(10));
    case GDK_KEY_F11: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(11));
    case GDK_KEY_F12: return static_cast<VTermKey>(VTERM_KEY_FUNCTION(12));
    default:
      return VTERM_KEY_NONE;
  }
}

void show_context_menu(const std::shared_ptr<TermWidgetState>& st, GtkWidget* area, double x, double y) {
  if (st->ctx_popover) {
    gtk_popover_popdown(GTK_POPOVER(st->ctx_popover));
    gtk_widget_unparent(st->ctx_popover);
    st->ctx_popover = nullptr;
  }

  GtkWidget* pop = gtk_popover_new();
  gtk_widget_set_parent(pop, area);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  GdkRectangle rect{static_cast<int>(x), static_cast<int>(y), 1, 1};
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &rect);

  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_margin_top(box, 4);
  gtk_widget_set_margin_bottom(box, 4);
  gtk_widget_set_margin_start(box, 4);
  gtk_widget_set_margin_end(box, 4);

  struct MenuActionBox {
    std::weak_ptr<TermWidgetState> wp;
    std::function<void()> cb;
  };
  auto on_menu_clicked = +[](GtkButton*, gpointer data) {
    auto* h = static_cast<MenuActionBox*>(data);
    if (auto s = h->wp.lock()) {
      if (s->ctx_popover) gtk_popover_popdown(GTK_POPOVER(s->ctx_popover));
      if (h->cb) h->cb();
    }
  };
  auto add_btn = [&](const char* label, bool enabled, std::function<void()> cb) {
    GtkWidget* btn = gtk_button_new_with_label(label);
    gtk_button_set_has_frame(GTK_BUTTON(btn), FALSE);
    gtk_widget_set_halign(btn, GTK_ALIGN_FILL);
    gtk_widget_set_sensitive(btn, enabled ? TRUE : FALSE);
    auto* holder = new MenuActionBox{st->weak_from_this(), std::move(cb)};
    g_signal_connect_data(
        btn,
        "clicked",
        G_CALLBACK(on_menu_clicked),
        holder,
        [](gpointer data, GClosure*) { delete static_cast<MenuActionBox*>(data); },
        static_cast<GConnectFlags>(0));
    gtk_box_append(GTK_BOX(box), btn);
  };

  add_btn("Copy (Ctrl+Shift+C)", st->has_selection, [w = st->weak_from_this()]() {
    if (auto s = w.lock()) s->copy_selection();
  });
  add_btn("Paste (Ctrl+Shift+V)", true, [w = st->weak_from_this()]() {
    if (auto s = w.lock()) s->paste_clipboard();
  });
  add_btn("Clear", true, [w = st->weak_from_this()]() {
    if (auto s = w.lock()) {
      if (s->session) {
        s->scroll_offset = 0;
        s->session->clear_scrollback();
        s->queue_draw();
      }
    }
  });
  add_btn("Restart Shell", true, [w = st->weak_from_this()]() {
    if (auto s = w.lock()) {
      if (s->session) {
        s->scroll_offset = 0;
        s->session->restart(s->cwd);
        s->attach_fd_watch();
        s->queue_draw();
      }
    }
  });

  gtk_popover_set_child(GTK_POPOVER(pop), box);
  st->ctx_popover = pop;
  gtk_popover_popup(GTK_POPOVER(pop));
}

void apply_props(const std::shared_ptr<TermWidgetState>& st,
                 const std::unordered_map<std::string, cppsh::NativeValue>& props) {
  std::string new_session_id = st->session_id;
  std::string new_cwd = st->cwd;

  if (auto it = props.find("sessionId"); it != props.end() && it->second.is_string()) {
    new_session_id = it->second.as_string();
  }
  if (auto it = props.find("cwd"); it != props.end() && it->second.is_string()) {
    new_cwd = it->second.as_string();
  }

  bool font_changed = false;
  if (auto it = props.find("fontFamily"); it != props.end() && it->second.is_string()) {
    if (!it->second.as_string().empty() && st->font_family != it->second.as_string()) {
      st->font_family = it->second.as_string();
      font_changed = true;
    }
  }
  if (auto it = props.find("fontSize"); it != props.end() && it->second.is_number()) {
    double sz = std::clamp(it->second.as_number(), 8.0, 32.0);
    if (std::fabs(st->font_size - sz) > 0.05) {
      st->font_size = sz;
      font_changed = true;
    }
  }
  if (font_changed) {
    st->metrics_dirty = true;
    if (auto* w = static_cast<GtkWidget*>(g_weak_ref_get(&st->area_ref))) {
      st->sync_grid_size(w, gtk_widget_get_width(w), gtk_widget_get_height(w));
      g_object_unref(w);
    }
  }

  TerminalPalette pal = st->palette;
  auto apply_hex = [&](const char* key, TerminalRgb& dst) {
    if (auto it = props.find(key); it != props.end() && it->second.is_string()) {
      if (auto rgb = parse_terminal_hex_color(it->second.as_string())) {
        dst = *rgb;
      }
    }
  };
  apply_hex("bg", pal.bg);
  apply_hex("fg", pal.fg);
  apply_hex("cursor", pal.cursor);
  apply_hex("selectionBg", pal.selection_bg);
  if (auto it = props.find("ansi"); it != props.end() && it->second.is_array()) {
    const auto& arr = it->second.as_array();
    for (size_t i = 0; i < std::min<size_t>(16, arr.size()); ++i) {
      if (arr[i].is_string()) {
        if (auto rgb = parse_terminal_hex_color(arr[i].as_string())) {
          pal.ansi[i] = *rgb;
          pal.has_ansi = true;
        }
      }
    }
  }
  st->palette = pal;

  if (new_session_id.empty()) new_session_id = "default";
  st->bind_session(new_session_id, new_cwd);

  if (auto it = props.find("restartNonce"); it != props.end() && it->second.is_number()) {
    int n = static_cast<int>(it->second.as_number());
    if (n != st->last_restart_nonce) {
      st->last_restart_nonce = n;
      if (n > 0 && st->session) {
        st->scroll_offset = 0;
        st->session->restart(new_cwd);
        st->attach_fd_watch();
      }
    }
  }
  if (auto it = props.find("clearNonce"); it != props.end() && it->second.is_number()) {
    int n = static_cast<int>(it->second.as_number());
    if (n != st->last_clear_nonce) {
      st->last_clear_nonce = n;
      if (n > 0 && st->session) {
        st->scroll_offset = 0;
        st->session->clear_scrollback();
      }
    }
  }

  st->queue_draw();
}

}  // namespace

cppsh::linux_platform::NativeWidgetFactory create_terminal_widget_factory(
    std::shared_ptr<TerminalManager> manager) {
  return [manager = std::move(manager)](
             cppsh::NodeId /*node_id*/,
             std::function<void(cppsh::NativeValue)> emit_event)
             -> cppsh::linux_platform::NativeWidgetHost {
    auto st = std::make_shared<TermWidgetState>();
    st->manager = manager;
    st->emit_event = std::move(emit_event);

    GtkWidget* area = gtk_drawing_area_new();
    st->area = area;
    g_weak_ref_init(&st->area_ref, area);

    gtk_widget_set_focusable(area, TRUE);
    gtk_widget_set_hexpand(area, TRUE);
    gtk_widget_set_vexpand(area, TRUE);
    gtk_widget_set_cursor_from_name(area, "text");

    // Draw function
    auto* draw_holder = new std::shared_ptr<TermWidgetState>(st);
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(area),
        &draw_terminal,
        draw_holder,
        [](gpointer data) { delete static_cast<std::shared_ptr<TermWidgetState>*>(data); });

    // Resize signal
    g_signal_connect_data(
        area,
        "resize",
        G_CALLBACK(+[](GtkDrawingArea* da, int w, int h, gpointer data) {
          auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          if (auto s = wp ? wp->lock() : nullptr) {
            s->sync_grid_size(GTK_WIDGET(da), w, h);
          }
        }),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));

    // Clean up popover & fd watch on destroy
    g_signal_connect_data(
        area,
        "destroy",
        G_CALLBACK(+[](GtkWidget*, gpointer data) {
          auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          if (auto s = wp ? wp->lock() : nullptr) {
            s->detach_fd_watch();
            if (s->session) s->session->set_callbacks({});
            if (s->ctx_popover) {
              gtk_widget_unparent(s->ctx_popover);
              s->ctx_popover = nullptr;
            }
          }
        }),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));

    // Focus controller
    GtkEventController* focus_ctrl = gtk_event_controller_focus_new();
    g_signal_connect_data(
        focus_ctrl,
        "enter",
        G_CALLBACK(+[](GtkEventControllerFocus*, gpointer data) {
          auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          if (auto s = wp ? wp->lock() : nullptr) {
            s->has_focus = true;
            if (s->session) s->session->send_focus(true);
            s->queue_draw();
          }
        }),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));
    g_signal_connect_data(
        focus_ctrl,
        "leave",
        G_CALLBACK(+[](GtkEventControllerFocus*, gpointer data) {
          auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          if (auto s = wp ? wp->lock() : nullptr) {
            s->has_focus = false;
            if (s->session) s->session->send_focus(false);
            s->queue_draw();
          }
        }),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(area, focus_ctrl);

    // Keyboard controller
    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    g_signal_connect_data(
        key_ctrl,
        "key-pressed",
        G_CALLBACK(+[](GtkEventControllerKey*,
                       guint keyval,
                       guint /*keycode*/,
                       GdkModifierType mods,
                       gpointer data) -> gboolean {
          auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          auto s = wp ? wp->lock() : nullptr;
          if (!s || !s->session) return FALSE;

          const bool ctrl = (mods & GDK_CONTROL_MASK) != 0;
          const bool shift = (mods & GDK_SHIFT_MASK) != 0;
          const bool alt = (mods & GDK_ALT_MASK) != 0;

          // App-level drawer toggle shortcut passthrough (Ctrl+J / Ctrl+`)
          if (ctrl && !shift && !alt &&
              (keyval == GDK_KEY_j || keyval == GDK_KEY_J || keyval == GDK_KEY_grave)) {
            cppsh::NativeValue::Object ev;
            ev["key"] = cppsh::NativeValue(keyval == GDK_KEY_grave ? "ctrl+`" : "ctrl+j");
            s->emit_simple("shortcut", std::move(ev));
            return TRUE;
          }

          // Copy / Paste
          if (ctrl && shift && !alt && (keyval == GDK_KEY_c || keyval == GDK_KEY_C)) {
            s->copy_selection();
            return TRUE;
          }
          if (ctrl && shift && !alt && (keyval == GDK_KEY_v || keyval == GDK_KEY_V)) {
            s->paste_clipboard();
            return TRUE;
          }

          // Scrollback navigation with Shift+PageUp / Shift+PageDown
          if (shift && !ctrl && !alt && keyval == GDK_KEY_Page_Up) {
            int max_sb = s->session->scrollback_lines();
            s->scroll_offset = std::min(max_sb, s->scroll_offset + std::max(1, s->last_rows / 2));
            s->queue_draw();
            return TRUE;
          }
          if (shift && !ctrl && !alt && keyval == GDK_KEY_Page_Down) {
            s->scroll_offset = std::max(0, s->scroll_offset - std::max(1, s->last_rows / 2));
            s->queue_draw();
            return TRUE;
          }

          // Ignore bare modifier presses
          if (keyval == GDK_KEY_Shift_L || keyval == GDK_KEY_Shift_R ||
              keyval == GDK_KEY_Control_L || keyval == GDK_KEY_Control_R ||
              keyval == GDK_KEY_Alt_L || keyval == GDK_KEY_Alt_R ||
              keyval == GDK_KEY_Super_L || keyval == GDK_KEY_Super_R ||
              keyval == GDK_KEY_Caps_Lock || keyval == GDK_KEY_Meta_L ||
              keyval == GDK_KEY_Meta_R) {
            return FALSE;
          }

          s->has_selection = false;
          s->scroll_offset = 0;

          VTermModifier vmod = gdk_mods_to_vterm(mods);
          VTermKey vk = gdk_keyval_to_vterm(keyval);
          if (vk != VTERM_KEY_NONE) {
            s->session->send_key(vk, vmod);
            s->queue_draw();
            return TRUE;
          }

          guint32 uc = gdk_keyval_to_unicode(keyval);
          if (uc != 0) {
            // Strip Shift for printable characters (already encoded in `uc`)
            int clean_mod = static_cast<int>(vmod) & ~static_cast<int>(VTERM_MOD_SHIFT);
            s->session->send_unichar(uc, static_cast<VTermModifier>(clean_mod));
            s->queue_draw();
            return TRUE;
          }
          return FALSE;
        }),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(area, key_ctrl);

    // Scroll controller
    GtkEventController* scroll_ctrl =
        gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect_data(
        scroll_ctrl,
        "scroll",
        G_CALLBACK(+[](GtkEventControllerScroll*, double /*dx*/, double dy, gpointer data)
                       -> gboolean {
          auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          auto s = wp ? wp->lock() : nullptr;
          if (!s || !s->session) return FALSE;
          if (s->snap.alt_screen) {
            int steps = std::max(1, std::min(5, static_cast<int>(std::ceil(std::fabs(dy) * 3.0))));
            VTermKey key = (dy < 0) ? VTERM_KEY_UP : VTERM_KEY_DOWN;
            for (int i = 0; i < steps; ++i) s->session->send_key(key, VTERM_MOD_NONE);
            return TRUE;
          }
          int delta = static_cast<int>(std::round(-dy * 3.0));
          if (delta == 0) delta = (dy < 0) ? 1 : -1;
          int max_sb = s->session->scrollback_lines();
          s->scroll_offset = std::clamp(s->scroll_offset + delta, 0, max_sb);
          s->queue_draw();
          return TRUE;
        }),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(area, scroll_ctrl);

    // Mouse click (focus, single/double/triple click selection, right-click menu)
    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
    auto on_click_pressed = +[](GtkGestureClick* g, int n_press, double x, double y, gpointer data) {
      auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
      auto s = wp ? wp->lock() : nullptr;
      if (!s) return;
      GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
      gtk_widget_grab_focus(w);

      guint btn = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
      if (btn == GDK_BUTTON_SECONDARY) {
        show_context_menu(s, w, x, y);
        return;
      }
      if (btn == GDK_BUTTON_PRIMARY) {
        CellCoord c = s->pixel_to_cell(x, y);
        if (n_press == 2) {
          // Select word under cursor
          int row_idx = c.abs_row - (s->snap.scrollback_lines - s->snap.scroll_offset);
          if (row_idx >= 0 && row_idx < static_cast<int>(s->snap.lines.size())) {
            const auto& cells = s->snap.lines[static_cast<size_t>(row_idx)].cells;
            auto is_word = [&](int col) {
              if (col < 0 || col >= static_cast<int>(cells.size())) return false;
              uint32_t ch = cells[static_cast<size_t>(col)].chars[0];
              return ch != 0 && ch != ' ' && ch != '\t';
            };
            int l = c.col;
            int r = c.col;
            while (l > 0 && is_word(l - 1)) --l;
            while (r + 1 < static_cast<int>(cells.size()) && is_word(r + 1)) ++r;
            s->sel_anchor = CellCoord{c.abs_row, l};
            s->sel_focus = CellCoord{c.abs_row, r};
            s->has_selection = true;
            s->selecting = false;
          }
        } else if (n_press >= 3) {
          // Select full row
          s->sel_anchor = CellCoord{c.abs_row, 0};
          s->sel_focus = CellCoord{c.abs_row, std::max(0, s->snap.cols - 1)};
          s->has_selection = true;
          s->selecting = false;
        } else {
          s->sel_anchor = c;
          s->sel_focus = c;
          s->has_selection = false;
          s->selecting = true;
        }
        s->queue_draw();
      }
    };
    g_signal_connect_data(
        click,
        "pressed",
        G_CALLBACK(on_click_pressed),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(area, GTK_EVENT_CONTROLLER(click));

    // Drag selection
    GtkGesture* drag = gtk_gesture_drag_new();
    auto on_drag_update = +[](GtkGestureDrag* g, double ox, double oy, gpointer data) {
      auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
      auto s = wp ? wp->lock() : nullptr;
      if (!s || !s->selecting) return;
      double sx = 0.0;
      double sy = 0.0;
      gtk_gesture_drag_get_start_point(g, &sx, &sy);
      CellCoord cur = s->pixel_to_cell(sx + ox, sy + oy);
      s->sel_focus = cur;
      if (cur.abs_row != s->sel_anchor.abs_row || cur.col != s->sel_anchor.col) {
        s->has_selection = true;
      }
      s->queue_draw();
    };
    g_signal_connect_data(
        drag,
        "drag-update",
        G_CALLBACK(on_drag_update),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));
    g_signal_connect_data(
        drag,
        "drag-end",
        G_CALLBACK(+[](GtkGestureDrag*, double, double, gpointer data) {
          auto* wp = static_cast<std::weak_ptr<TermWidgetState>*>(data);
          if (auto s = wp ? wp->lock() : nullptr) {
            s->selecting = false;
          }
        }),
        new std::weak_ptr<TermWidgetState>(st),
        [](gpointer data, GClosure*) { delete static_cast<std::weak_ptr<TermWidgetState>*>(data); },
        static_cast<GConnectFlags>(0));
    gtk_widget_add_controller(area, GTK_EVENT_CONTROLLER(drag));

    cppsh::linux_platform::NativeWidgetHost host;
    host.widget = area;
    host.on_props = [st](const std::unordered_map<std::string, cppsh::NativeValue>& props) {
      apply_props(st, props);
    };
    return host;
  };
}

}  // namespace cppsh::ade
