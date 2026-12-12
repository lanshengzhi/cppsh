#include "ade_host.hpp"

#include "cppsh/engine/engine.hpp"
#include "proc_runner.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace cppsh::ade {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr size_t kDefaultMaxTextBytes = 1024U * 1024U;
constexpr size_t kMaxTextBytesCap = 64U * 1024U * 1024U;
constexpr size_t kDefaultMaxBase64Bytes = 10U * 1024U * 1024U;
constexpr auto kConfigDebounce = std::chrono::milliseconds(180);

const std::set<std::string> kWatchedConfigFiles = {
    "config.json",
    "trust.json",
    "provider-credentials.json",
    "model-catalog-cache.json",
};

bool is_within_root(const fs::path& root, const fs::path& target) {
  auto rit = root.begin();
  auto tit = target.begin();
  for (; rit != root.end(); ++rit, ++tit) {
    if (tit == target.end() || *rit != *tit) return false;
  }
  return true;
}

std::string guess_mime_type(const fs::path& path) {
  std::string ext = path.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (ext == ".png") return "image/png";
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".gif") return "image/gif";
  if (ext == ".webp") return "image/webp";
  if (ext == ".svg") return "image/svg+xml";
  if (ext == ".bmp") return "image/bmp";
  if (ext == ".avif") return "image/avif";
  if (ext == ".ico") return "image/x-icon";
  return "application/octet-stream";
}

std::string to_base64(std::span<const uint8_t> data) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);
  for (size_t i = 0; i < data.size(); i += 3) {
    uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < data.size()) v |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < data.size()) v |= static_cast<uint32_t>(data[i + 2]);
    out.push_back(kAlphabet[(v >> 18) & 0x3F]);
    out.push_back(kAlphabet[(v >> 12) & 0x3F]);
    out.push_back(i + 1 < data.size() ? kAlphabet[(v >> 6) & 0x3F] : '=');
    out.push_back(i + 2 < data.size() ? kAlphabet[v & 0x3F] : '=');
  }
  return out;
}

fs::path home_dir() {
  std::string home = non_empty_env("HOME");
  if (!home.empty()) return fs::path(home);
  return {};
}

std::set<fs::path> pike_config_dirs() {
  std::set<fs::path> dirs;
  auto add = [&](fs::path p) {
    if (p.empty()) return;
    p = fs::path(expand_tilde(p.string())).lexically_normal();
    while (p.has_parent_path() && p.filename().empty()) p = p.parent_path();
    if (!p.empty()) dirs.insert(std::move(p));
  };

  std::string pike_agent = non_empty_env("PIKE_AGENT_DIR");
  std::string cfg = non_empty_env("PIKE_CONFIG_DIR");
  if (!cfg.empty()) {
    add(cfg);
  } else if (!pike_agent.empty()) {
    add(pike_agent);
  } else {
    std::string xdg = non_empty_env("XDG_CONFIG_HOME");
    if (!xdg.empty()) add(fs::path(xdg) / "pike");
    else if (auto h = home_dir(); !h.empty()) add(h / ".config" / "pike");
  }

  std::string data = non_empty_env("PIKE_DATA_DIR");
  if (!data.empty()) {
    add(data);
  } else if (!pike_agent.empty()) {
    add(pike_agent);
  } else {
    std::string xdg = non_empty_env("XDG_DATA_HOME");
    if (!xdg.empty()) add(fs::path(xdg) / "pike");
    else if (auto h = home_dir(); !h.empty()) add(h / ".local" / "share" / "pike");
  }

  std::string state = non_empty_env("PIKE_STATE_DIR");
  if (!state.empty()) {
    add(state);
  } else if (auto h = home_dir(); !h.empty()) {
    std::string xdg_state = non_empty_env("XDG_STATE_HOME");
    add(!xdg_state.empty() ? fs::path(xdg_state) / "pike" : h / ".local" / "state" / "pike");
  }

  // Also watch ~/.config/pike when distinct and already present on disk.
  if (auto h = home_dir(); !h.empty()) {
    std::error_code ec;
    fs::path legacy = h / ".config" / "pike";
    if (fs::is_directory(legacy, ec)) add(legacy);
  }
  return dirs;
}

std::string editor_basename(const std::string& cmd) {
  std::string base = fs::path(cmd).filename().string();
  std::transform(base.begin(), base.end(), base.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (base.ends_with(".exe")) base.resize(base.size() - 4);
  return base;
}

std::vector<std::string> build_editor_argv(const std::string& abs_path,
                                           int line,
                                           const std::string& editor_cmd) {
  std::vector<std::string> argv;
  if (editor_cmd.empty()) {
    argv.push_back("xdg-open");
    argv.push_back(abs_path);
    return argv;
  }
  argv = split_command_line(editor_cmd);
  if (argv.empty()) {
    argv.push_back("xdg-open");
    argv.push_back(abs_path);
    return argv;
  }

  const std::string base = editor_basename(argv[0]);
  const bool has_line = line > 0;
  const std::string line_str = std::to_string(line);

  static const std::set<std::string> kColonGoto = {
      "code", "code-insiders", "codium", "vscodium", "cursor", "windsurf",
      "zed", "subl", "sublime_text", "atom", "mate", "bbedit"};
  static const std::set<std::string> kPlusGoto = {
      "vim", "nvim", "vi", "nano", "emacs", "emacsclient", "micro", "hx", "helix",
      "kak", "gedit", "mg", "joe"};
  static const std::set<std::string> kJetBrains = {
      "idea", "idea64", "pycharm", "pycharm64", "webstorm", "webstorm64", "goland",
      "clion", "clion64", "phpstorm", "rubymine", "rider"};

  if (base == "code" || base == "code-insiders" || base == "codium" || base == "vscodium" ||
      base == "cursor" || base == "windsurf") {
    if (has_line) {
      argv.push_back("-g");
      argv.push_back(abs_path + ":" + line_str);
    } else {
      argv.push_back(abs_path);
    }
  } else if (kColonGoto.contains(base)) {
    argv.push_back(has_line ? (abs_path + ":" + line_str) : abs_path);
  } else if (kPlusGoto.contains(base)) {
    if (has_line) argv.push_back("+" + line_str);
    argv.push_back(abs_path);
  } else if (base == "kate") {
    if (has_line) {
      argv.push_back("-l");
      argv.push_back(line_str);
    }
    argv.push_back(abs_path);
  } else if (base == "notepad++") {
    if (has_line) argv.push_back("-n" + line_str);
    argv.push_back(abs_path);
  } else if (kJetBrains.contains(base)) {
    if (has_line) {
      argv.push_back("--line");
      argv.push_back(line_str);
    }
    argv.push_back(abs_path);
  } else {
    // Generic editors and xdg-open receive just the file path.
    argv.push_back(abs_path);
  }
  return argv;
}

void register_fs_fns(NativeRegistry::ModuleBuilder mod,
                     std::shared_ptr<HostWorkerPool> pool,
                     std::shared_ptr<FsHost> host) {
  mod.async_fn("readFileText",
               [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                 if (args.empty() || !args[0].is_object()) {
                   done(NativeAsyncResult::reject("readFileText expects { root, path, maxBytes? }"));
                   return;
                 }
                 const auto& obj = args[0].as_object();
                 auto root_it = obj.find("root");
                 auto path_it = obj.find("path");
                 if (root_it == obj.end() || path_it == obj.end() ||
                     !root_it->second.is_string() || !path_it->second.is_string()) {
                   done(NativeAsyncResult::reject("readFileText requires string root and path"));
                   return;
                 }
                 std::string root_arg = root_it->second.as_string();
                 std::string path_arg = path_it->second.as_string();
                 size_t max_bytes = kDefaultMaxTextBytes;
                 if (auto it = obj.find("maxBytes");
                     it != obj.end() && it->second.is_number() && it->second.as_number() > 0) {
                   max_bytes = std::min(kMaxTextBytesCap, static_cast<size_t>(it->second.as_number()));
                 }

                 pool->enqueue([root_arg = std::move(root_arg),
                                path_arg = std::move(path_arg),
                                max_bytes,
                                done = std::move(done)]() mutable {
                   try {
                     std::error_code ec;
                     fs::path root = fs::weakly_canonical(expand_tilde(root_arg), ec);
                     if (ec || !fs::is_directory(root, ec)) {
                       done(NativeAsyncResult::reject("invalid workspace root: " + root_arg));
                       return;
                     }
                     fs::path candidate = fs::path(expand_tilde(path_arg));
                     if (!candidate.is_absolute()) candidate = root / candidate;
                     fs::path target = fs::weakly_canonical(candidate, ec);
                     if (ec || !is_within_root(root, target)) {
                       done(NativeAsyncResult::reject("path escapes workspace root"));
                       return;
                     }
                     if (!fs::is_regular_file(target, ec) || ec) {
                       done(NativeAsyncResult::reject("not a regular file: " + path_arg));
                       return;
                     }
                     auto file_size = fs::file_size(target, ec);
                     if (ec) {
                       done(NativeAsyncResult::reject("failed to stat file"));
                       return;
                     }
                     std::ifstream ifs(target, std::ios::binary);
                     if (!ifs) {
                       done(NativeAsyncResult::reject("failed to open file"));
                       return;
                     }
                     const size_t to_read = static_cast<size_t>(std::min<uintmax_t>(file_size, max_bytes));
                     std::string content(to_read, '\0');
                     if (to_read > 0) {
                       ifs.read(content.data(), static_cast<std::streamsize>(to_read));
                       content.resize(static_cast<size_t>(ifs.gcount()));
                     }

                     NativeValue::Object out;
                     out["content"] = std::move(content);
                     out["truncated"] = file_size > max_bytes;
                     out["sizeBytes"] = static_cast<double>(file_size);
                     done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                   } catch (const std::exception& e) {
                     done(NativeAsyncResult::reject(e.what()));
                   }
                 });
               })
      .async_fn("readFileBase64",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  if (args.empty() || !args[0].is_object()) {
                    done(NativeAsyncResult::reject("readFileBase64 expects { path, maxBytes? }"));
                    return;
                  }
                  const auto& obj = args[0].as_object();
                  auto path_it = obj.find("path");
                  if (path_it == obj.end() || !path_it->second.is_string()) {
                    done(NativeAsyncResult::reject("readFileBase64 requires string path"));
                    return;
                  }
                  std::string path_arg = path_it->second.as_string();
                  std::string root_arg;
                  if (auto it = obj.find("root"); it != obj.end() && it->second.is_string()) {
                    root_arg = it->second.as_string();
                  }
                  size_t max_bytes = kDefaultMaxBase64Bytes;
                  if (auto it = obj.find("maxBytes");
                      it != obj.end() && it->second.is_number() && it->second.as_number() > 0) {
                    max_bytes = std::min(kDefaultMaxBase64Bytes,
                                         static_cast<size_t>(it->second.as_number()));
                  }

                  pool->enqueue([path_arg = std::move(path_arg),
                                 root_arg = std::move(root_arg),
                                 max_bytes,
                                 done = std::move(done)]() mutable {
                    try {
                      std::error_code ec;
                      fs::path p = fs::path(expand_tilde(path_arg));
                      if (!root_arg.empty()) {
                        fs::path root = fs::weakly_canonical(expand_tilde(root_arg), ec);
                        if (ec || !fs::is_directory(root, ec)) {
                          done(NativeAsyncResult::reject("invalid workspace root"));
                          return;
                        }
                        if (!p.is_absolute()) p = root / p;
                        p = fs::weakly_canonical(p, ec);
                        if (ec || !is_within_root(root, p)) {
                          done(NativeAsyncResult::reject("path escapes workspace root"));
                          return;
                        }
                      } else {
                        p = fs::weakly_canonical(p, ec);
                        if (ec) {
                          done(NativeAsyncResult::reject("invalid file path"));
                          return;
                        }
                      }
                      if (!fs::is_regular_file(p, ec) || ec) {
                        done(NativeAsyncResult::reject("not a regular file"));
                        return;
                      }
                      auto file_size = fs::file_size(p, ec);
                      if (ec) {
                        done(NativeAsyncResult::reject("failed to stat file"));
                        return;
                      }
                      if (file_size > max_bytes) {
                        done(NativeAsyncResult::reject("file exceeds maxBytes limit (" +
                                                       std::to_string(max_bytes) + " bytes)"));
                        return;
                      }
                      std::ifstream ifs(p, std::ios::binary);
                      if (!ifs) {
                        done(NativeAsyncResult::reject("failed to open file"));
                        return;
                      }
                      std::vector<uint8_t> bytes(static_cast<size_t>(file_size));
                      if (!bytes.empty()) {
                        ifs.read(reinterpret_cast<char*>(bytes.data()),
                                 static_cast<std::streamsize>(bytes.size()));
                        bytes.resize(static_cast<size_t>(ifs.gcount()));
                      }

                      NativeValue::Object out;
                      out["base64"] = to_base64(bytes);
                      out["mimeType"] = guess_mime_type(p);
                      out["sizeBytes"] = static_cast<double>(file_size);
                      done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("writeExportFile",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  if (args.size() < 2 || !args[0].is_string() || !args[1].is_string()) {
                    done(NativeAsyncResult::reject("writeExportFile expects (path, content)"));
                    return;
                  }
                  std::string path_arg = args[0].as_string();
                  std::string content = args[1].as_string();
                  pool->enqueue([path_arg = std::move(path_arg),
                                 content = std::move(content),
                                 done = std::move(done)]() mutable {
                    std::error_code ec;
                    fs::path p = fs::path(expand_tilde(path_arg));
                    if (fs::is_directory(p, ec)) {
                      done(NativeAsyncResult::reject("export target is a directory"));
                      return;
                    }
                    if (p.has_parent_path()) {
                      fs::create_directories(p.parent_path(), ec);
                      if (ec) {
                        done(NativeAsyncResult::reject("failed to create export directory: " +
                                                       ec.message()));
                        return;
                      }
                    }
                    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
                    if (!ofs) {
                      done(NativeAsyncResult::reject("failed to open export file for writing"));
                      return;
                    }
                    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
                    ofs.flush();
                    if (!ofs) {
                      done(NativeAsyncResult::reject("failed to write export file"));
                      return;
                    }
                    done(NativeAsyncResult::resolve(NativeValue(nullptr)));
                  });
                })
      .async_fn("openInEditor",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  if (args.empty() || !args[0].is_object()) {
                    done(NativeAsyncResult::reject("openInEditor expects { path, line?, editorCmd? }"));
                    return;
                  }
                  const auto& obj = args[0].as_object();
                  auto path_it = obj.find("path");
                  if (path_it == obj.end() || !path_it->second.is_string() ||
                      path_it->second.as_string().empty()) {
                    done(NativeAsyncResult::reject("openInEditor requires non-empty path"));
                    return;
                  }
                  std::string path_arg = path_it->second.as_string();
                  int line = 0;
                  if (auto it = obj.find("line"); it != obj.end() && it->second.is_number()) {
                    line = std::max(0, static_cast<int>(it->second.as_number()));
                  }
                  std::string editor_cmd;
                  if (auto it = obj.find("editorCmd"); it != obj.end() && it->second.is_string()) {
                    editor_cmd = trim_ascii(it->second.as_string());
                  }
                  pool->enqueue([path_arg = std::move(path_arg), line, editor_cmd = std::move(editor_cmd),
                                 done = std::move(done)]() mutable {
                    try {
                      std::error_code ec;
                      fs::path p = fs::path(expand_tilde(path_arg));
                      if (!p.is_absolute()) p = fs::current_path(ec) / p;
                      p = fs::weakly_canonical(p, ec);
                      if (ec) p = p.lexically_normal();
                      std::string cmd = editor_cmd;
                      if (cmd.empty()) cmd = non_empty_env("VISUAL");
                      if (cmd.empty()) cmd = non_empty_env("EDITOR");
                      auto argv = build_editor_argv(p.string(), line, trim_ascii(cmd));
                      spawn_detached(argv);
                      done(NativeAsyncResult::resolve(NativeValue(nullptr)));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("watchPikeConfig",
                [host](std::span<const NativeValue>, NativeAsyncCallback done) {
                  try {
                    host->watch_pike_config();
                    done(NativeAsyncResult::resolve(NativeValue(nullptr)));
                  } catch (const std::exception& e) {
                    done(NativeAsyncResult::reject(e.what()));
                  }
                })
      .async_fn("hostPaths",
                [](std::span<const NativeValue>, NativeAsyncCallback done) {
                  std::string home = home_dir().string();
                  std::string data_base = non_empty_env("XDG_DATA_HOME");
                  if (data_base.empty() && !home.empty()) {
                    data_base = (fs::path(home) / ".local" / "share").string();
                  }
                  fs::path data_dir = data_base.empty()
                                          ? fs::path("/tmp") / "cppsh-ade"
                                          : fs::path(data_base) / "cppsh-ade";
                  NativeValue::Object out;
                  out["homeDir"] = home;
                  out["dataDir"] = data_dir.string();
                  out["worktreesDir"] = (data_dir / "worktrees").string();
                  done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                });
}

}  // namespace

struct FsHost::Impl {
  explicit Impl(HostOptions opts)
      : options_(std::move(opts)),
        event_sink_(options_.event_sink ? *options_.event_sink : HostEventSink{}),
        pool_(options_.worker_pool ? options_.worker_pool
                                   : std::make_shared<HostWorkerPool>(4)) {}

  ~Impl() { shutdown(); }

  void set_event_sink(HostEventSink sink) {
    std::lock_guard lock(mu_);
    event_sink_ = std::move(sink);
  }

  void set_engine(cppsh::Engine* engine) {
    std::lock_guard lock(mu_);
    engine_ = engine;
  }

  void emit_config_changed() {
    HostEventSink sink;
    cppsh::Engine* engine = nullptr;
    {
      std::lock_guard lock(mu_);
      if (stopped_) return;
      sink = event_sink_;
      engine = engine_;
    }
    if (sink) {
      sink("pike_config_changed", NativeValue(nullptr));
    } else if (engine) {
      engine->emit_host_event("host/fs", "pike_config_changed", NativeValue(nullptr));
    }
  }

  // Adds an inotify watch on `dir` (or its nearest existing ancestor when `dir` does not exist yet).
  // Returns true when a watch on the exact target directory was newly added.
  bool add_watch_for(const fs::path& dir) {
    if (dir.empty()) return false;
    std::error_code ec;
    fs::path probe = dir;
    bool exact = fs::is_directory(probe, ec);
    while (!exact) {
      fs::path parent = probe.parent_path();
      if (parent.empty() || parent == probe) break;
      probe = parent;
      ec.clear();
      exact = fs::is_directory(probe, ec);
    }
    if (!exact) return false;

    std::string key = probe.lexically_normal().string();
    if (ancestor_watches_.contains(key)) return false;
    constexpr uint32_t kMask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_CREATE |
                               IN_DELETE | IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF;
    int wd = ::inotify_add_watch(inotify_fd_, key.c_str(), kMask);
    if (wd < 0) return false;
    ancestor_watches_[key] = wd;
    wd_to_path_[wd] = key;
    const bool is_target = exact && probe == dir;
    target_dirs_[key] = is_target;
    return is_target;
  }

  bool refresh_watches() {
    bool found_existing_config = false;
    for (const auto& dir : target_dirs_list_) {
      if (!add_watch_for(dir)) continue;
      // Close the race where the directory and its config file were created before
      // inotify_add_watch() attached to the new directory.
      for (const auto& name : kWatchedConfigFiles) {
        std::error_code ec;
        if (fs::is_regular_file(dir / name, ec) && !ec) {
          found_existing_config = true;
          break;
        }
      }
    }
    return found_existing_config;
  }

  void watch_loop() {
    std::vector<char> buf(64 * 1024);
    bool pending_emit = false;
    Clock::time_point last_event{};

    for (;;) {
      int timeout_ms = -1;
      if (pending_emit) {
        auto since = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - last_event);
        if (since >= kConfigDebounce) {
          pending_emit = false;
          emit_config_changed();
          timeout_ms = -1;
        } else {
          timeout_ms = static_cast<int>((kConfigDebounce - since).count());
        }
      }

      pollfd fds[2] = {
          pollfd{inotify_fd_, POLLIN, 0},
          pollfd{wake_pipe_[0], POLLIN, 0},
      };
      int pr = ::poll(fds, 2, timeout_ms);
      if (pr < 0) {
        if (errno == EINTR) continue;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        continue;
      }
      if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
        char drain[64];
        while (::read(wake_pipe_[0], drain, sizeof(drain)) > 0) {
        }
        break;
      }
      if (pr <= 0) continue;

      if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
        for (;;) {
          ssize_t n = ::read(inotify_fd_, buf.data(), buf.size());
          if (n < 0) {
            if (errno == EINTR) continue;
            break;
          }
          if (n == 0) break;
          size_t offset = 0;
          bool discovered_dir = false;
          while (offset + sizeof(inotify_event) <= static_cast<size_t>(n)) {
            const auto* ev = reinterpret_cast<const inotify_event*>(buf.data() + offset);
            offset += sizeof(inotify_event) + ev->len;
            auto path_it = wd_to_path_.find(ev->wd);
            if (path_it == wd_to_path_.end()) continue;
            if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
              discovered_dir = true;
              continue;
            }
            if ((ev->mask & (IN_CREATE | IN_MOVED_TO)) && (ev->mask & IN_ISDIR)) {
              discovered_dir = true;
            }
            if (ev->len == 0 || ev->name[0] == '\0') continue;
            std::string_view name(ev->name, strnlen(ev->name, ev->len));
            if (kWatchedConfigFiles.contains(std::string(name))) {
              auto dir_it = target_dirs_.find(path_it->second);
              if (dir_it != target_dirs_.end() && dir_it->second) {
                pending_emit = true;
                last_event = Clock::now();
              }
            } else if (!discovered_dir) {
              // A missing target config directory may have just been created.
              for (const auto& dir : target_dirs_list_) {
                if (dir.filename() == name && dir.parent_path().string() == path_it->second) {
                  discovered_dir = true;
                  break;
                }
              }
            }
          }
          if (discovered_dir && refresh_watches()) {
            pending_emit = true;
            last_event = Clock::now();
          }
          if (static_cast<size_t>(n) < buf.size()) break;
        }
      }
    }
  }

  void watch_pike_config() {
    std::lock_guard lock(lifecycle_mu_);
    if (stopped_) throw std::runtime_error("host/fs has been shut down");
    if (watching_) return;

    std::set<fs::path> dirs = pike_config_dirs();
    target_dirs_list_.assign(dirs.begin(), dirs.end());

    inotify_fd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd_ < 0) {
      throw std::runtime_error(std::string("inotify_init1 failed: ") + std::strerror(errno));
    }
    if (::pipe2(wake_pipe_, O_NONBLOCK | O_CLOEXEC) != 0) {
      int e = errno;
      ::close(inotify_fd_);
      inotify_fd_ = -1;
      throw std::runtime_error(std::string("pipe2 failed: ") + std::strerror(e));
    }

    refresh_watches();
    try {
      watch_thread_ = std::thread([this]() { watch_loop(); });
    } catch (...) {
      ::close(inotify_fd_);
      inotify_fd_ = -1;
      ::close(wake_pipe_[0]);
      ::close(wake_pipe_[1]);
      wake_pipe_[0] = -1;
      wake_pipe_[1] = -1;
      ancestor_watches_.clear();
      wd_to_path_.clear();
      target_dirs_.clear();
      throw;
    }
    watching_ = true;
  }

  void shutdown() {
    std::lock_guard lock(lifecycle_mu_);
    if (stopped_) return;
    stopped_ = true;
    if (watching_) {
      char b = 1;
      ssize_t rc = ::write(wake_pipe_[1], &b, 1);
      (void)rc;
    }
    if (watch_thread_.joinable()) watch_thread_.join();
    {
      std::lock_guard mu_lock(mu_);
      engine_ = nullptr;
    }
    if (inotify_fd_ >= 0) {
      ::close(inotify_fd_);
      inotify_fd_ = -1;
    }
    if (wake_pipe_[0] >= 0) {
      ::close(wake_pipe_[0]);
      wake_pipe_[0] = -1;
    }
    if (wake_pipe_[1] >= 0) {
      ::close(wake_pipe_[1]);
      wake_pipe_[1] = -1;
    }
    ancestor_watches_.clear();
    wd_to_path_.clear();
    target_dirs_.clear();
    target_dirs_list_.clear();
    watching_ = false;
  }

  HostOptions options_;
  mutable std::mutex mu_;
  HostEventSink event_sink_;
  cppsh::Engine* engine_ = nullptr;
  std::shared_ptr<HostWorkerPool> pool_;

  std::mutex lifecycle_mu_;
  bool watching_ = false;
  bool stopped_ = false;
  int inotify_fd_ = -1;
  int wake_pipe_[2]{-1, -1};
  std::thread watch_thread_;
  std::vector<fs::path> target_dirs_list_;
  std::map<std::string, int> ancestor_watches_;
  std::map<int, std::string> wd_to_path_;
  std::map<std::string, bool> target_dirs_;
};

FsHost::FsHost(HostOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
FsHost::~FsHost() = default;
void FsHost::set_event_sink(HostEventSink sink) { impl_->set_event_sink(std::move(sink)); }
void FsHost::set_engine(cppsh::Engine* engine) { impl_->set_engine(engine); }
void FsHost::watch_pike_config() { impl_->watch_pike_config(); }
void FsHost::shutdown() { impl_->shutdown(); }
std::shared_ptr<HostWorkerPool> FsHost::worker_pool() const { return impl_->pool_; }

void register_host_fs(NativeRegistry& registry, HostOptions options) {
  auto host = std::make_shared<FsHost>(std::move(options));
  register_host_fs(registry, std::move(host));
}

void register_host_fs(NativeRegistry& registry, std::shared_ptr<FsHost> host) {
  if (!host) host = std::make_shared<FsHost>(HostOptions{});
  register_fs_fns(registry.module("host/fs"), host->worker_pool(), std::move(host));
}

void register_host_modules(NativeRegistry& registry, HostOptions options) {
  if (!options.worker_pool) options.worker_pool = std::make_shared<HostWorkerPool>(4);
  register_host_pike(registry, options);
  register_host_git(registry, options);
  register_host_fs(registry, options);
}

void register_host_modules(NativeRegistry& registry, std::shared_ptr<PikeHost> pike_host) {
  if (!pike_host) pike_host = std::make_shared<PikeHost>(HostOptions{});
  HostOptions options = pike_host->host_options();
  register_host_pike(registry, std::move(pike_host));
  register_host_git(registry, options);
  register_host_fs(registry, options);
}

}  // namespace cppsh::ade
