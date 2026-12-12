#include "cppsh/platform/linux/linux_desktop_services.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cppsh::linux_platform {

namespace {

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
      gtk_window_set_titlebar(win, nullptr);
    }
  } else if (wp.titlebar_style == TitlebarStyle::Custom) {
    // Already realized: drop server/GTK chrome safely without critical warnings.
    gtk_window_set_decorated(win, FALSE);
  }

  if (wp.maximized) {
    gtk_window_maximize(win);
  } else {
    gtk_window_unmaximize(win);
  }

  if (wp.fullscreen) {
    gtk_window_fullscreen(win);
  } else {
    gtk_window_unfullscreen(win);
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
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      std::string text;
      std::function<void(DesktopVoidResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(text), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          std::unique_ptr<Payload> p(static_cast<Payload*>(data));
          if (p->host->is_alive && !p->host->is_alive()) return G_SOURCE_REMOVE;
          if (GdkDisplay* dpy = gdk_display_get_default()) {
            if (GdkClipboard* cb = gdk_display_get_clipboard(dpy)) {
              gdk_clipboard_set_text(cb, p->text.c_str());
            }
          }
          if (p->done) p->done(DesktopVoidResult::success());
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  svc.clipboard_read_text = [shared_host](std::function<void(DesktopStringResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      std::function<void(DesktopStringResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* p = static_cast<Payload*>(data);
          if (p->host->is_alive && !p->host->is_alive()) {
            delete p;
            return G_SOURCE_REMOVE;
          }
          GdkDisplay* dpy = gdk_display_get_default();
          GdkClipboard* cb = dpy ? gdk_display_get_clipboard(dpy) : nullptr;
          if (!cb) {
            if (p->done) p->done(DesktopStringResult::ok_value(""));
            delete p;
            return G_SOURCE_REMOVE;
          }
          gdk_clipboard_read_text_async(
              cb,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                GError* err = nullptr;
                char* txt = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, &err);
                if (err) {
                  g_error_free(err);
                  if (rp->done) rp->done(DesktopStringResult::ok_value(""));
                } else {
                  std::string out = txt ? txt : "";
                  g_free(txt);
                  if (rp->done) rp->done(DesktopStringResult::ok_value(std::move(out)));
                }
              },
              p);
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  // ---- Clipboard image ----
  svc.clipboard_write_image = [shared_host](ClipboardImage img,
                                            std::function<void(DesktopVoidResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      ClipboardImage img;
      std::function<void(DesktopVoidResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(img), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          std::unique_ptr<Payload> p(static_cast<Payload*>(data));
          if (p->host->is_alive && !p->host->is_alive()) return G_SOURCE_REMOVE;
          GdkDisplay* dpy = gdk_display_get_default();
          GdkClipboard* cb = dpy ? gdk_display_get_clipboard(dpy) : nullptr;
          if (!cb) {
            if (p->done) p->done(DesktopVoidResult::fail("clipboard unavailable"));
            return G_SOURCE_REMOVE;
          }
          GBytes* bytes = g_bytes_new(p->img.bytes.data(), p->img.bytes.size());
          GError* err = nullptr;
          GdkTexture* tex = gdk_texture_new_from_bytes(bytes, &err);
          g_bytes_unref(bytes);
          if (err || !tex) {
            std::string msg = err ? err->message : "failed to decode clipboard image";
            if (err) g_error_free(err);
            if (tex) g_object_unref(tex);
            if (p->done) p->done(DesktopVoidResult::fail(std::move(msg)));
            return G_SOURCE_REMOVE;
          }
          gdk_clipboard_set_texture(cb, tex);
          g_object_unref(tex);
          if (p->done) p->done(DesktopVoidResult::success());
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  svc.clipboard_read_image = [shared_host](std::function<void(DesktopImageResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      std::function<void(DesktopImageResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* p = static_cast<Payload*>(data);
          if (p->host->is_alive && !p->host->is_alive()) {
            delete p;
            return G_SOURCE_REMOVE;
          }
          GdkDisplay* dpy = gdk_display_get_default();
          GdkClipboard* cb = dpy ? gdk_display_get_clipboard(dpy) : nullptr;
          if (!cb) {
            if (p->done) p->done(DesktopImageResult::empty());
            delete p;
            return G_SOURCE_REMOVE;
          }
          gdk_clipboard_read_texture_async(
              cb,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                GError* err = nullptr;
                GdkTexture* tex =
                    gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(source), res, &err);
                if (err || !tex) {
                  if (err) g_error_free(err);
                  if (tex) g_object_unref(tex);
                  if (rp->done) rp->done(DesktopImageResult::empty());
                  return;
                }
                GBytes* png_bytes = gdk_texture_save_to_png_bytes(tex);
                ClipboardImage out;
                out.mime_type = "image/png";
                out.width = gdk_texture_get_width(tex);
                out.height = gdk_texture_get_height(tex);
                if (png_bytes) {
                  gsize len = 0;
                  const auto* raw = static_cast<const uint8_t*>(g_bytes_get_data(png_bytes, &len));
                  if (raw && len > 0) {
                    out.bytes.assign(raw, raw + len);
                  }
                  g_bytes_unref(png_bytes);
                }
                g_object_unref(tex);
                if (rp->done) rp->done(DesktopImageResult::ok_image(std::move(out)));
              },
              p);
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  // ---- Open File Dialog ----
  svc.open_file_dialog = [shared_host](OpenFileDialogOptions opts,
                                       std::function<void(DesktopPathsResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      OpenFileDialogOptions opts;
      std::function<void(DesktopPathsResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(opts), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* p = static_cast<Payload*>(data);
          if (p->host->is_alive && !p->host->is_alive()) {
            delete p;
            return G_SOURCE_REMOVE;
          }
          GtkFileDialog* dlg = gtk_file_dialog_new();
          if (!p->opts.title.empty()) gtk_file_dialog_set_title(dlg, p->opts.title.c_str());
          if (!p->opts.accept_label.empty()) {
            gtk_file_dialog_set_accept_label(dlg, p->opts.accept_label.c_str());
          }
          if (!p->opts.default_path.empty()) {
            GFile* folder = g_file_new_for_path(p->opts.default_path.c_str());
            gtk_file_dialog_set_initial_folder(dlg, folder);
            g_object_unref(folder);
          }
          configure_file_dialog_filters(dlg, p->opts.filters);

          GtkWindow* parent =
              p->host->resolve_window ? p->host->resolve_window(WindowActionRequest{}) : nullptr;

          if (p->opts.multiple) {
            gtk_file_dialog_open_multiple(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                  GError* err = nullptr;
                  GListModel* files =
                      gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    if (rp->done) rp->done(std::move(r));
                    return;
                  }
                  std::vector<std::string> out;
                  if (files) {
                    guint n = g_list_model_get_n_items(files);
                    out.reserve(n);
                    for (guint i = 0; i < n; ++i) {
                      auto* f = static_cast<GFile*>(g_list_model_get_item(files, i));
                      if (f) {
                        std::string path = gfile_to_path_or_uri(f);
                        if (!path.empty()) out.push_back(std::move(path));
                        g_object_unref(f);
                      }
                    }
                    g_object_unref(files);
                  }
                  if (rp->done) rp->done(DesktopPathsResult::ok_paths(std::move(out)));
                },
                p);
          } else {
            gtk_file_dialog_open(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                  GError* err = nullptr;
                  GFile* f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    if (rp->done) rp->done(std::move(r));
                    return;
                  }
                  if (!f) {
                    if (rp->done) rp->done(DesktopPathsResult::cancel());
                    return;
                  }
                  std::string path = gfile_to_path_or_uri(f);
                  g_object_unref(f);
                  if (rp->done) rp->done(DesktopPathsResult::ok_paths({std::move(path)}));
                },
                p);
          }
          g_object_unref(dlg);
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  // ---- Open Folder Dialog ----
  svc.open_folder_dialog = [shared_host](OpenFolderDialogOptions opts,
                                         std::function<void(DesktopPathsResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      OpenFolderDialogOptions opts;
      std::function<void(DesktopPathsResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(opts), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* p = static_cast<Payload*>(data);
          if (p->host->is_alive && !p->host->is_alive()) {
            delete p;
            return G_SOURCE_REMOVE;
          }
          GtkFileDialog* dlg = gtk_file_dialog_new();
          if (!p->opts.title.empty()) gtk_file_dialog_set_title(dlg, p->opts.title.c_str());
          if (!p->opts.accept_label.empty()) {
            gtk_file_dialog_set_accept_label(dlg, p->opts.accept_label.c_str());
          }
          if (!p->opts.default_path.empty()) {
            GFile* folder = g_file_new_for_path(p->opts.default_path.c_str());
            gtk_file_dialog_set_initial_folder(dlg, folder);
            g_object_unref(folder);
          }

          GtkWindow* parent =
              p->host->resolve_window ? p->host->resolve_window(WindowActionRequest{}) : nullptr;

          if (p->opts.multiple) {
            gtk_file_dialog_select_multiple_folders(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                  GError* err = nullptr;
                  GListModel* files = gtk_file_dialog_select_multiple_folders_finish(
                      GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    if (rp->done) rp->done(std::move(r));
                    return;
                  }
                  std::vector<std::string> out;
                  if (files) {
                    guint n = g_list_model_get_n_items(files);
                    out.reserve(n);
                    for (guint i = 0; i < n; ++i) {
                      auto* f = static_cast<GFile*>(g_list_model_get_item(files, i));
                      if (f) {
                        std::string path = gfile_to_path_or_uri(f);
                        if (!path.empty()) out.push_back(std::move(path));
                        g_object_unref(f);
                      }
                    }
                    g_object_unref(files);
                  }
                  if (rp->done) rp->done(DesktopPathsResult::ok_paths(std::move(out)));
                },
                p);
          } else {
            gtk_file_dialog_select_folder(
                dlg,
                parent,
                nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                  std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                  GError* err = nullptr;
                  GFile* f =
                      gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, &err);
                  if (err) {
                    DesktopPathsResult r = is_dialog_dismissed_error(err)
                                               ? DesktopPathsResult::cancel()
                                               : DesktopPathsResult::fail(err->message);
                    g_error_free(err);
                    if (rp->done) rp->done(std::move(r));
                    return;
                  }
                  if (!f) {
                    if (rp->done) rp->done(DesktopPathsResult::cancel());
                    return;
                  }
                  std::string path = gfile_to_path_or_uri(f);
                  g_object_unref(f);
                  if (rp->done) rp->done(DesktopPathsResult::ok_paths({std::move(path)}));
                },
                p);
          }
          g_object_unref(dlg);
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  // ---- Save File Dialog ----
  svc.save_file_dialog = [shared_host](SaveFileDialogOptions opts,
                                       std::function<void(DesktopPathResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      SaveFileDialogOptions opts;
      std::function<void(DesktopPathResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(opts), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* p = static_cast<Payload*>(data);
          if (p->host->is_alive && !p->host->is_alive()) {
            delete p;
            return G_SOURCE_REMOVE;
          }
          GtkFileDialog* dlg = gtk_file_dialog_new();
          if (!p->opts.title.empty()) gtk_file_dialog_set_title(dlg, p->opts.title.c_str());
          if (!p->opts.accept_label.empty()) {
            gtk_file_dialog_set_accept_label(dlg, p->opts.accept_label.c_str());
          }
          if (!p->opts.default_path.empty()) {
            GFile* folder = g_file_new_for_path(p->opts.default_path.c_str());
            gtk_file_dialog_set_initial_folder(dlg, folder);
            g_object_unref(folder);
          }
          if (!p->opts.default_name.empty()) {
            gtk_file_dialog_set_initial_name(dlg, p->opts.default_name.c_str());
          }
          configure_file_dialog_filters(dlg, p->opts.filters);

          GtkWindow* parent =
              p->host->resolve_window ? p->host->resolve_window(WindowActionRequest{}) : nullptr;

          gtk_file_dialog_save(
              dlg,
              parent,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                GError* err = nullptr;
                GFile* f = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), res, &err);
                if (err) {
                  DesktopPathResult r = is_dialog_dismissed_error(err)
                                            ? DesktopPathResult::cancel()
                                            : DesktopPathResult::fail(err->message);
                  g_error_free(err);
                  if (rp->done) rp->done(std::move(r));
                  return;
                }
                if (!f) {
                  if (rp->done) rp->done(DesktopPathResult::cancel());
                  return;
                }
                std::string path = gfile_to_path_or_uri(f);
                g_object_unref(f);
                if (rp->done) rp->done(DesktopPathResult::ok_path(std::move(path)));
              },
              p);
          g_object_unref(dlg);
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  // ---- External URI Launcher ----
  svc.open_external = [shared_host](std::string uri, std::function<void(DesktopVoidResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      std::string uri;
      std::function<void(DesktopVoidResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(uri), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          auto* p = static_cast<Payload*>(data);
          if (p->host->is_alive && !p->host->is_alive()) {
            delete p;
            return G_SOURCE_REMOVE;
          }
          GtkUriLauncher* launcher = gtk_uri_launcher_new(p->uri.c_str());
          GtkWindow* parent =
              p->host->resolve_window ? p->host->resolve_window(WindowActionRequest{}) : nullptr;
          gtk_uri_launcher_launch(
              launcher,
              parent,
              nullptr,
              [](GObject* source, GAsyncResult* res, gpointer user_data) {
                std::unique_ptr<Payload> rp(static_cast<Payload*>(user_data));
                GError* err = nullptr;
                gboolean ok =
                    gtk_uri_launcher_launch_finish(GTK_URI_LAUNCHER(source), res, &err);
                if (!ok || err) {
                  std::string msg = err ? err->message : "failed to launch external URI";
                  if (err) g_error_free(err);
                  if (rp->done) rp->done(DesktopVoidResult::fail(std::move(msg)));
                } else {
                  if (rp->done) rp->done(DesktopVoidResult::success());
                }
              },
              p);
          g_object_unref(launcher);
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  // ---- Desktop Notifications (GNotification) ----
  svc.notify = [shared_host](NotificationOptions opts,
                             std::function<void(DesktopVoidResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      NotificationOptions opts;
      std::function<void(DesktopVoidResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(opts), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          std::unique_ptr<Payload> p(static_cast<Payload*>(data));
          if (p->host->is_alive && !p->host->is_alive()) return G_SOURCE_REMOVE;
          GtkApplication* app = p->host->get_application ? p->host->get_application() : nullptr;
          if (!app || !g_application_get_is_registered(G_APPLICATION(app))) {
            if (p->done) {
              p->done(DesktopVoidResult::fail(
                  "desktop notification requires a registered GtkApplication"));
            }
            return G_SOURCE_REMOVE;
          }
          GNotification* notif = g_notification_new(p->opts.title.c_str());
          if (!p->opts.body.empty()) {
            g_notification_set_body(notif, p->opts.body.c_str());
          }
          if (!p->opts.icon.empty()) {
            GError* ierr = nullptr;
            GIcon* icon = g_icon_new_for_string(p->opts.icon.c_str(), &ierr);
            if (ierr) {
              g_error_free(ierr);
            } else if (icon) {
              g_notification_set_icon(notif, icon);
              g_object_unref(icon);
            }
          }
          g_notification_set_priority(notif, to_gnotification_priority(p->opts.priority));
          g_application_send_notification(G_APPLICATION(app),
                                          p->opts.id.empty() ? nullptr : p->opts.id.c_str(),
                                          notif);
          g_object_unref(notif);
          if (p->done) p->done(DesktopVoidResult::success());
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  // ---- Imperative Window Actions ----
  svc.window_action = [shared_host](WindowActionRequest req,
                                    std::function<void(DesktopVoidResult)> done) {
    struct Payload {
      std::shared_ptr<LinuxDesktopHost> host;
      WindowActionRequest req;
      std::function<void(DesktopVoidResult)> done;
    };
    auto* pl = new Payload{shared_host, std::move(req), std::move(done)};
    g_main_context_invoke(
        nullptr,
        [](gpointer data) -> gboolean {
          std::unique_ptr<Payload> p(static_cast<Payload*>(data));
          if (p->host->is_alive && !p->host->is_alive()) return G_SOURCE_REMOVE;
          GtkWindow* win = p->host->resolve_window ? p->host->resolve_window(p->req) : nullptr;
          if (!win) {
            if (p->done) p->done(DesktopVoidResult::fail("target window not found"));
            return G_SOURCE_REMOVE;
          }
          switch (p->req.action) {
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
          if (p->done) p->done(DesktopVoidResult::success());
          return G_SOURCE_REMOVE;
        },
        pl);
  };

  return svc;
}

}  // namespace cppsh::linux_platform
