#include "cppsh/platform/linux/linux_desktop_services.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cppsh::linux_platform {

namespace {

bool is_host_alive(const std::shared_ptr<LinuxDesktopHost>& host) noexcept {
  return host && (!host->is_alive || host->is_alive());
}

template <typename Fn>
void invoke_on_main_if_alive(std::shared_ptr<LinuxDesktopHost> host, Fn&& fn) {
  struct MainTask {
    std::shared_ptr<LinuxDesktopHost> host;
    std::decay_t<Fn> fn;
  };
  auto* task = new MainTask{std::move(host), std::forward<Fn>(fn)};
  g_main_context_invoke(
      nullptr,
      [](gpointer data) -> gboolean {
        std::unique_ptr<MainTask> t(static_cast<MainTask*>(data));
        if (!is_host_alive(t->host)) return G_SOURCE_REMOVE;
        t->fn(t->host);
        return G_SOURCE_REMOVE;
      },
      task);
}

template <typename ResultT>
struct AsyncDoneState {
  std::shared_ptr<LinuxDesktopHost> host;
  std::function<void(ResultT)> done;

  void finish(ResultT result) {
    if (is_host_alive(host) && done) {
      done(std::move(result));
    }
  }
};

std::vector<std::string> extract_glist_model_paths(GListModel* files) {
  std::vector<std::string> out;
  if (!files) return out;
  guint n = g_list_model_get_n_items(files);
  out.reserve(n);
  for (guint i = 0; i < n; ++i) {
    auto* f = static_cast<GFile*>(g_list_model_get_item(files, i));
    if (f) {
      if (char* p = g_file_get_path(f)) {
        if (*p != '\0') out.emplace_back(p);
        g_free(p);
      } else if (char* u = g_file_get_uri(f)) {
        if (*u != '\0') out.emplace_back(u);
        g_free(u);
      }
      g_object_unref(f);
    }
  }
  return out;
}

void configure_file_dialog_filters(GtkFileDialog* dlg,
                                   const std::vector<FileDialogFilter>& filters) {
  if (filters.empty()) return;
  GListStore* store = g_list_store_new(GTK_TYPE_FILE_FILTER);
  GtkFileFilter* first_filter = nullptr;

  for (const auto& f : filters) {
    GtkFileFilter* gf = gtk_file_filter_new();
    if (!f.name.empty()) {
      gtk_file_filter_set_name(gf, f.name.c_str());
    }
    for (const auto& ext : f.extensions) {
      if (ext.empty()) continue;
      if (ext == "*") {
        gtk_file_filter_add_pattern(gf, "*");
      } else {
        std::string suffix = ext;
        if (!suffix.empty() && suffix[0] == '.') suffix.erase(0, 1);
        if (!suffix.empty()) {
          gtk_file_filter_add_suffix(gf, suffix.c_str());
        }
      }
    }
    for (const auto& mime : f.mime_types) {
      if (!mime.empty()) {
        gtk_file_filter_add_mime_type(gf, mime.c_str());
      }
    }
    g_list_store_append(store, gf);
    if (!first_filter) first_filter = gf;
    g_object_unref(gf);
  }

  gtk_file_dialog_set_filters(dlg, G_LIST_MODEL(store));
  if (first_filter) {
    gtk_file_dialog_set_default_filter(dlg, first_filter);
  }
  g_object_unref(store);
}

std::string gfile_to_path_or_uri(GFile* file) {
  if (!file) return {};
  if (char* p = g_file_get_path(file)) {
    std::string out(p);
    g_free(p);
    return out;
  }
  if (char* u = g_file_get_uri(file)) {
    std::string out(u);
    g_free(u);
    return out;
  }
  return {};
}

bool is_dialog_dismissed_error(const GError* err) noexcept {
  if (!err) return false;
  return g_error_matches(err, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
         g_error_matches(err, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED) ||
         g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}

GNotificationPriority to_gnotification_priority(NotificationPriority p) noexcept {
  switch (p) {
    case NotificationPriority::Low:
      return G_NOTIFICATION_PRIORITY_LOW;
    case NotificationPriority::Normal:
      return G_NOTIFICATION_PRIORITY_NORMAL;
    case NotificationPriority::High:
      return G_NOTIFICATION_PRIORITY_HIGH;
    case NotificationPriority::Urgent:
      return G_NOTIFICATION_PRIORITY_URGENT;
  }
  return G_NOTIFICATION_PRIORITY_NORMAL;
}

}  // namespace

void apply_gtk_window_props(GtkWindow* win, const WindowProps& wp) {
  if (!win) return;

  if (!wp.title.empty()) {
    gtk_window_set_title(win, wp.title.c_str());
  }

  bool want_decorated = wp.decorated && (wp.titlebar_style != TitlebarStyle::Hidden);
  gtk_window_set_decorated(win, want_decorated ? TRUE : FALSE);
  gtk_window_set_resizable(win, wp.resizable ? TRUE : FALSE);

  // In GTK 4, gtk_window_set_titlebar() MUST only be called before the window is realized
  // (calling it after realize logs a GLib critical warning).
  if (!gtk_widget_get_realized(GTK_WIDGET(win))) {
    if (wp.titlebar_style == TitlebarStyle::Custom) {
      GtkWidget* hidden_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
      gtk_widget_set_visible(hidden_bar, FALSE);
      gtk_window_set_titlebar(win, hidden_bar);
    } else if (wp.titlebar_style == TitlebarStyle::Default) {
      if (wp.titlebar_height > 0.0f) {
        GtkWidget* header = gtk_header_bar_new();
        gtk_widget_set_size_request(header, -1, static_cast<int>(std::lround(wp.titlebar_height)));
        gtk_window_set_titlebar(win, header);
      } else {
        gtk_window_set_titlebar(win, nullptr);
      }
    }
  } else if (wp.titlebar_style == TitlebarStyle::Custom) {
    // Already realized: drop server/GTK chrome safely without critical warnings.
    gtk_window_set_decorated(win, FALSE);
  } else if (wp.titlebar_style == TitlebarStyle::Default && wp.titlebar_height > 0.0f) {
    if (GtkWidget* tb = gtk_window_get_titlebar(win); tb && gtk_widget_get_visible(tb)) {
      gtk_widget_set_size_request(tb, -1, static_cast<int>(std::lround(wp.titlebar_height)));
    }
  }

  if (wp.maximized.has_value()) {
    if (*wp.maximized) {
      gtk_window_maximize(win);
    } else {
      gtk_window_unmaximize(win);
    }
  }

  if (wp.fullscreen.has_value()) {
    if (*wp.fullscreen) {
      gtk_window_fullscreen(win);
    } else {
      gtk_window_unfullscreen(win);
    }
  }
}

FileDropEvent parse_uri_list_drop(std::string_view uri_list, Points x, Points y) {
  FileDropEvent ev;
  ev.x = x;
  ev.y = y;

  size_t pos = 0;
  while (pos < uri_list.size()) {
    size_t eol = uri_list.find('\n', pos);
    std::string_view line =
        (eol == std::string_view::npos) ? uri_list.substr(pos) : uri_list.substr(pos, eol - pos);
    pos = (eol == std::string_view::npos) ? uri_list.size() : eol + 1;

    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
      line.remove_suffix(1);
    }
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
      line.remove_prefix(1);
    }
    if (line.empty() || line.front() == '#') continue;

    std::string uri(line);
    ev.uris.push_back(uri);

    if (line.starts_with("file://")) {
      GFile* gf = g_file_new_for_uri(uri.c_str());
      if (gf) {
        if (char* p = g_file_get_path(gf)) {
          ev.paths.emplace_back(p);
          g_free(p);
        }
        g_object_unref(gf);
      }
    }
  }
  return ev;
}

DesktopServices make_linux_desktop_services(LinuxDesktopHost host) {
  auto shared_host = std::make_shared<LinuxDesktopHost>(std::move(host));
  DesktopServices svc;

  // ---- Clipboard text ----
  svc.clipboard_write_text = [shared_host](std::string text,
                                           std::function<void(DesktopVoidResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [text = std::move(text), done = std::move(done)](const std::shared_ptr<LinuxDesktopHost>&) {
          if (GdkDisplay* dpy = gdk_display_get_default()) {
            if (GdkClipboard* cb = gdk_display_get_clipboard(dpy)) {
              gdk_clipboard_set_text(cb, text.c_str());
            }
          }
          if (done) done(DesktopVoidResult::success());
        });
  };

  svc.clipboard_read_text = [shared_host](std::function<void(DesktopStringResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [done = std::move(done)](const std::shared_ptr<LinuxDesktopHost>& h) mutable {
          GdkDisplay* dpy = gdk_display_get_default();
          GdkClipboard* cb = dpy ? gdk_display_get_clipboard(dpy) : nullptr;
          if (!cb) {
            if (done) done(DesktopStringResult::ok_value(""));
            return;
          }
          auto* state = new AsyncDoneState<DesktopStringResult>{h, std::move(done)};
          gdk_clipboard_read_text_async(
              cb,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<AsyncDoneState<DesktopStringResult>> rp(
                    static_cast<AsyncDoneState<DesktopStringResult>*>(user_data));
                GError* err = nullptr;
                char* txt = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, &err);
                if (err) {
                  g_error_free(err);
                  rp->finish(DesktopStringResult::ok_value(""));
                } else {
                  std::string out = txt ? txt : "";
                  g_free(txt);
                  rp->finish(DesktopStringResult::ok_value(std::move(out)));
                }
              },
              state);
        });
  };

  // ---- Clipboard format probe (synchronous GdkContentFormats check on main thread) ----
  svc.clipboard_probe = [shared_host](std::function<void(ClipboardFormats)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [done = std::move(done)](const std::shared_ptr<LinuxDesktopHost>&) mutable {
          ClipboardFormats out;
          if (GdkDisplay* dpy = gdk_display_get_default()) {
            if (GdkClipboard* cb = gdk_display_get_clipboard(dpy)) {
              GdkContentFormats* formats = gdk_clipboard_get_formats(cb);
              if (formats) {
                out.has_text =
                    gdk_content_formats_contain_mime_type(formats, "text/plain") ||
                    gdk_content_formats_contain_mime_type(formats, "text/plain;charset=utf-8") ||
                    gdk_content_formats_contain_mime_type(formats, "UTF8_STRING") ||
                    gdk_content_formats_contain_mime_type(formats, "STRING") ||
                    gdk_content_formats_contain_mime_type(formats, "TEXT");
                gsize n_mimes = 0;
                const char* const* mimes = gdk_content_formats_get_mime_types(formats, &n_mimes);
                for (gsize i = 0; i < n_mimes; ++i) {
                  if (g_str_has_prefix(mimes[i], "image/")) {
                    out.has_image = true;
                    break;
                  }
                }
              }
            }
          }
          if (done) done(out);
        });
  };

  // ---- Clipboard image (off-thread GTask encode/decode; main-thread GdkClipboard access only) ----
  svc.clipboard_write_image = [shared_host](ClipboardImage img,
                                            std::function<void(DesktopVoidResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [img = std::move(img), done = std::move(done)](
            const std::shared_ptr<LinuxDesktopHost>& h) mutable {
          GdkDisplay* dpy = gdk_display_get_default();
          GdkClipboard* cb = dpy ? gdk_display_get_clipboard(dpy) : nullptr;
          if (!cb) {
            if (done) done(DesktopVoidResult::fail("clipboard unavailable"));
            return;
          }

          struct DecodeJob {
            std::shared_ptr<LinuxDesktopHost> host;
            std::vector<uint8_t> bytes;
            std::function<void(DesktopVoidResult)> done;
          };
          auto* job = new DecodeJob{h, std::move(img.bytes), std::move(done)};
          GTask* task = g_task_new(
              nullptr,
              nullptr,
              [](GObject* /*source*/, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<DecodeJob> jp(static_cast<DecodeJob*>(user_data));
                GError* err = nullptr;
                auto* tex =
                    static_cast<GdkTexture*>(g_task_propagate_pointer(G_TASK(res), &err));
                if (!is_host_alive(jp->host)) {
                  if (err) g_error_free(err);
                  if (tex) g_object_unref(tex);
                  return;
                }
                if (err || !tex) {
                  std::string msg = err ? err->message : "failed to decode clipboard image";
                  if (err) g_error_free(err);
                  if (tex) g_object_unref(tex);
                  if (jp->done) jp->done(DesktopVoidResult::fail(std::move(msg)));
                  return;
                }
                GdkDisplay* d = gdk_display_get_default();
                GdkClipboard* clip = d ? gdk_display_get_clipboard(d) : nullptr;
                if (!clip) {
                  g_object_unref(tex);
                  if (jp->done) jp->done(DesktopVoidResult::fail("clipboard unavailable"));
                  return;
                }
                gdk_clipboard_set_texture(clip, tex);
                g_object_unref(tex);
                if (jp->done) jp->done(DesktopVoidResult::success());
              },
              job);
          g_task_set_task_data(task, job, nullptr);
          g_task_run_in_thread(
              task, [](GTask* t, gpointer /*src*/, gpointer task_data, GCancellable*) {
                auto* jp = static_cast<DecodeJob*>(task_data);
                GBytes* gbytes = g_bytes_new(jp->bytes.data(), jp->bytes.size());
                GError* err = nullptr;
                GdkTexture* tex = gdk_texture_new_from_bytes(gbytes, &err);
                g_bytes_unref(gbytes);
                if (err || !tex) {
                  if (err) {
                    g_task_return_error(t, err);
                  } else {
                    g_task_return_new_error(
                        t, G_IO_ERROR, G_IO_ERROR_FAILED, "failed to decode clipboard image");
                  }
                  if (tex) g_object_unref(tex);
                  return;
                }
                g_task_return_pointer(t, tex, g_object_unref);
              });
          g_object_unref(task);
        });
  };

  svc.clipboard_read_image = [shared_host](std::function<void(DesktopImageResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [done = std::move(done)](const std::shared_ptr<LinuxDesktopHost>& h) mutable {
          GdkDisplay* dpy = gdk_display_get_default();
          GdkClipboard* cb = dpy ? gdk_display_get_clipboard(dpy) : nullptr;
          if (!cb) {
            if (done) done(DesktopImageResult::empty());
            return;
          }
          auto* state = new AsyncDoneState<DesktopImageResult>{h, std::move(done)};
          gdk_clipboard_read_texture_async(
              cb,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<AsyncDoneState<DesktopImageResult>> rp(
                    static_cast<AsyncDoneState<DesktopImageResult>*>(user_data));
                GError* err = nullptr;
                GdkTexture* tex =
                    gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(source), res, &err);
                if (!is_host_alive(rp->host)) {
                  if (err) g_error_free(err);
                  if (tex) g_object_unref(tex);
                  return;
                }
                if (err || !tex) {
                  if (err) g_error_free(err);
                  if (tex) g_object_unref(tex);
                  rp->finish(DesktopImageResult::empty());
                  return;
                }

                struct EncodeJob {
                  std::shared_ptr<LinuxDesktopHost> host;
                  GdkTexture* tex = nullptr;  // owned ref
                  std::function<void(DesktopImageResult)> done;
                  ~EncodeJob() {
                    if (tex) g_object_unref(tex);
                  }
                };
                auto* job = new EncodeJob{rp->host, tex, std::move(rp->done)};
                GTask* task = g_task_new(
                    nullptr,
                    nullptr,
                    [](GObject* /*src*/, GAsyncResult* tres, gpointer udata) {
                      std::unique_ptr<EncodeJob> jp(static_cast<EncodeJob*>(udata));
                      GError* terr = nullptr;
                      auto* img = static_cast<ClipboardImage*>(
                          g_task_propagate_pointer(G_TASK(tres), &terr));
                      std::unique_ptr<ClipboardImage> img_guard(img);
                      if (terr) g_error_free(terr);
                      if (!is_host_alive(jp->host)) return;
                      if (!img_guard) {
                        if (jp->done) jp->done(DesktopImageResult::empty());
                        return;
                      }
                      if (jp->done) {
                        jp->done(DesktopImageResult::ok_image(std::move(*img_guard)));
                      }
                    },
                    job);
                g_task_set_task_data(task, job, nullptr);
                g_task_run_in_thread(
                    task, [](GTask* t, gpointer /*src*/, gpointer task_data, GCancellable*) {
                      auto* jp = static_cast<EncodeJob*>(task_data);
                      auto* out = new ClipboardImage();
                      out->mime_type = "image/png";
                      out->width = gdk_texture_get_width(jp->tex);
                      out->height = gdk_texture_get_height(jp->tex);
                      if (GBytes* png_bytes = gdk_texture_save_to_png_bytes(jp->tex)) {
                        gsize len = 0;
                        const auto* raw =
                            static_cast<const uint8_t*>(g_bytes_get_data(png_bytes, &len));
                        if (raw && len > 0) {
                          out->bytes.assign(raw, raw + len);
                        }
                        g_bytes_unref(png_bytes);
                      }
                      g_task_return_pointer(
                          t, out, [](gpointer p) { delete static_cast<ClipboardImage*>(p); });
                    });
                g_object_unref(task);
              },
              state);
        });
  };

  // ---- Open File Dialog ----
  svc.open_file_dialog = [shared_host](OpenFileDialogOptions opts,
                                       std::function<void(DesktopPathsResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [opts = std::move(opts), done = std::move(done)](
            const std::shared_ptr<LinuxDesktopHost>& h) mutable {
          GtkFileDialog* dlg = gtk_file_dialog_new();
          if (!opts.title.empty()) gtk_file_dialog_set_title(dlg, opts.title.c_str());
          if (!opts.accept_label.empty()) {
            gtk_file_dialog_set_accept_label(dlg, opts.accept_label.c_str());
          }
          if (!opts.default_path.empty()) {
            GFile* folder = g_file_new_for_path(opts.default_path.c_str());
            gtk_file_dialog_set_initial_folder(dlg, folder);
            g_object_unref(folder);
          }
          configure_file_dialog_filters(dlg, opts.filters);

          GtkWindow* parent =
              h->resolve_window ? h->resolve_window(WindowActionRequest{}) : nullptr;
          auto* state = new AsyncDoneState<DesktopPathsResult>{h, std::move(done)};

          if (opts.multiple) {
            gtk_file_dialog_open_multiple(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<AsyncDoneState<DesktopPathsResult>> rp(
                      static_cast<AsyncDoneState<DesktopPathsResult>*>(user_data));
                  GError* err = nullptr;
                  GListModel* files =
                      gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    rp->finish(std::move(r));
                    return;
                  }
                  std::vector<std::string> out = extract_glist_model_paths(files);
                  if (files) g_object_unref(files);
                  rp->finish(DesktopPathsResult::ok_paths(std::move(out)));
                },
                state);
          } else {
            gtk_file_dialog_open(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<AsyncDoneState<DesktopPathsResult>> rp(
                      static_cast<AsyncDoneState<DesktopPathsResult>*>(user_data));
                  GError* err = nullptr;
                  GFile* f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    rp->finish(std::move(r));
                    return;
                  }
                  if (!f) {
                    rp->finish(DesktopPathsResult::cancel());
                    return;
                  }
                  std::string path = gfile_to_path_or_uri(f);
                  g_object_unref(f);
                  rp->finish(DesktopPathsResult::ok_paths({std::move(path)}));
                },
                state);
          }
          g_object_unref(dlg);
        });
  };

  // ---- Open Folder Dialog ----
  svc.open_folder_dialog = [shared_host](OpenFolderDialogOptions opts,
                                         std::function<void(DesktopPathsResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [opts = std::move(opts), done = std::move(done)](
            const std::shared_ptr<LinuxDesktopHost>& h) mutable {
          GtkFileDialog* dlg = gtk_file_dialog_new();
          if (!opts.title.empty()) gtk_file_dialog_set_title(dlg, opts.title.c_str());
          if (!opts.accept_label.empty()) {
            gtk_file_dialog_set_accept_label(dlg, opts.accept_label.c_str());
          }
          if (!opts.default_path.empty()) {
            GFile* folder = g_file_new_for_path(opts.default_path.c_str());
            gtk_file_dialog_set_initial_folder(dlg, folder);
            g_object_unref(folder);
          }

          GtkWindow* parent =
              h->resolve_window ? h->resolve_window(WindowActionRequest{}) : nullptr;
          auto* state = new AsyncDoneState<DesktopPathsResult>{h, std::move(done)};

          if (opts.multiple) {
            gtk_file_dialog_select_multiple_folders(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<AsyncDoneState<DesktopPathsResult>> rp(
                      static_cast<AsyncDoneState<DesktopPathsResult>*>(user_data));
                  GError* err = nullptr;
                  GListModel* files = gtk_file_dialog_select_multiple_folders_finish(
                      GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    rp->finish(std::move(r));
                    return;
                  }
                  std::vector<std::string> out = extract_glist_model_paths(files);
                  if (files) g_object_unref(files);
                  rp->finish(DesktopPathsResult::ok_paths(std::move(out)));
                },
                state);
          } else {
            gtk_file_dialog_select_folder(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<AsyncDoneState<DesktopPathsResult>> rp(
                      static_cast<AsyncDoneState<DesktopPathsResult>*>(user_data));
                  GError* err = nullptr;
                  GFile* f =
                      gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    rp->finish(std::move(r));
                    return;
                  }
                  if (!f) {
                    rp->finish(DesktopPathsResult::cancel());
                    return;
                  }
                  std::string path = gfile_to_path_or_uri(f);
                  g_object_unref(f);
                  rp->finish(DesktopPathsResult::ok_paths({std::move(path)}));
                },
                state);
          }
          g_object_unref(dlg);
        });
  };

  // ---- Save File Dialog ----
  svc.save_file_dialog = [shared_host](SaveFileDialogOptions opts,
                                       std::function<void(DesktopPathResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [opts = std::move(opts), done = std::move(done)](
            const std::shared_ptr<LinuxDesktopHost>& h) mutable {
          GtkFileDialog* dlg = gtk_file_dialog_new();
          if (!opts.title.empty()) gtk_file_dialog_set_title(dlg, opts.title.c_str());
          if (!opts.accept_label.empty()) {
            gtk_file_dialog_set_accept_label(dlg, opts.accept_label.c_str());
          }
          if (!opts.default_path.empty()) {
            GFile* folder = g_file_new_for_path(opts.default_path.c_str());
            gtk_file_dialog_set_initial_folder(dlg, folder);
            g_object_unref(folder);
          }
          if (!opts.default_name.empty()) {
            gtk_file_dialog_set_initial_name(dlg, opts.default_name.c_str());
          }
          configure_file_dialog_filters(dlg, opts.filters);

          GtkWindow* parent =
              h->resolve_window ? h->resolve_window(WindowActionRequest{}) : nullptr;
          auto* state = new AsyncDoneState<DesktopPathResult>{h, std::move(done)};

          gtk_file_dialog_save(
              dlg,
              parent,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<AsyncDoneState<DesktopPathResult>> rp(
                    static_cast<AsyncDoneState<DesktopPathResult>*>(user_data));
                GError* err = nullptr;
                GFile* f = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), res, &err);
                if (err) {
                  DesktopPathResult r = is_dialog_dismissed_error(err)
                                            ? DesktopPathResult::cancel()
                                            : DesktopPathResult::fail(err->message);
                  g_error_free(err);
                  rp->finish(std::move(r));
                  return;
                }
                if (!f) {
                  rp->finish(DesktopPathResult::cancel());
                  return;
                }
                std::string path = gfile_to_path_or_uri(f);
                g_object_unref(f);
                rp->finish(DesktopPathResult::ok_path(std::move(path)));
              },
              state);
          g_object_unref(dlg);
        });
  };

  // ---- External URI Launcher ----
  svc.open_external = [shared_host](std::string uri, std::function<void(DesktopVoidResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [uri = std::move(uri), done = std::move(done)](
            const std::shared_ptr<LinuxDesktopHost>& h) mutable {
          GtkUriLauncher* launcher = gtk_uri_launcher_new(uri.c_str());
          GtkWindow* parent =
              h->resolve_window ? h->resolve_window(WindowActionRequest{}) : nullptr;
          auto* state = new AsyncDoneState<DesktopVoidResult>{h, std::move(done)};
          gtk_uri_launcher_launch(
              launcher,
              parent,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<AsyncDoneState<DesktopVoidResult>> rp(
                    static_cast<AsyncDoneState<DesktopVoidResult>*>(user_data));
                GError* err = nullptr;
                gboolean ok =
                    gtk_uri_launcher_launch_finish(GTK_URI_LAUNCHER(source), res, &err);
                if (!ok || err) {
                  std::string msg = err ? err->message : "failed to launch external URI";
                  if (err) g_error_free(err);
                  rp->finish(DesktopVoidResult::fail(std::move(msg)));
                } else {
                  rp->finish(DesktopVoidResult::success());
                }
              },
              state);
          g_object_unref(launcher);
        });
  };

  // ---- Desktop Notifications (GNotification) ----
  svc.notify = [shared_host](NotificationOptions opts,
                             std::function<void(DesktopVoidResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [opts = std::move(opts), done = std::move(done)](
            const std::shared_ptr<LinuxDesktopHost>& h) {
          GtkApplication* app = h->get_application ? h->get_application() : nullptr;
          if (!app || !g_application_get_is_registered(G_APPLICATION(app))) {
            if (done) {
              done(DesktopVoidResult::fail(
                  "desktop notification requires a registered GtkApplication"));
            }
            return;
          }
          GNotification* notif = g_notification_new(opts.title.c_str());
          if (!opts.body.empty()) {
            g_notification_set_body(notif, opts.body.c_str());
          }
          if (!opts.icon.empty()) {
            GError* ierr = nullptr;
            GIcon* icon = g_icon_new_for_string(opts.icon.c_str(), &ierr);
            if (ierr) {
              g_error_free(ierr);
            } else if (icon) {
              g_notification_set_icon(notif, icon);
              g_object_unref(icon);
            }
          }
          g_notification_set_priority(notif, to_gnotification_priority(opts.priority));
          g_application_send_notification(
              G_APPLICATION(app), opts.id.empty() ? nullptr : opts.id.c_str(), notif);
          g_object_unref(notif);
          if (done) done(DesktopVoidResult::success());
        });
  };

  // ---- Imperative Window Actions ----
  svc.window_action = [shared_host](WindowActionRequest req,
                                    std::function<void(DesktopVoidResult)> done) {
    invoke_on_main_if_alive(
        shared_host,
        [req = std::move(req), done = std::move(done)](
            const std::shared_ptr<LinuxDesktopHost>& h) {
          GtkWindow* win = h->resolve_window ? h->resolve_window(req) : nullptr;
          if (!win) {
            if (done) done(DesktopVoidResult::fail("target window not found"));
            return;
          }
          switch (req.action) {
            case WindowAction::Maximize:
              gtk_window_maximize(win);
              break;
            case WindowAction::Unmaximize:
              gtk_window_unmaximize(win);
              break;
            case WindowAction::Minimize:
              gtk_window_minimize(win);
              break;
            case WindowAction::Fullscreen:
              gtk_window_fullscreen(win);
              break;
            case WindowAction::Unfullscreen:
              gtk_window_unfullscreen(win);
              break;
            case WindowAction::RequestAttention:
              gtk_window_present(win);
              break;
            case WindowAction::Close:
              gtk_window_close(win);
              break;
          }
          if (done) done(DesktopVoidResult::success());
        });
  };

  return svc;
}

}  // namespace cppsh::linux_platform
