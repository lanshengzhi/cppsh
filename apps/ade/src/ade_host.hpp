#pragma once

#include "cppsh/core/extension.hpp"
#include "worker_pool.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cppsh {
class Engine;
}

namespace cppsh::ade {

// Thread-safe event sink invoked from host IO threads (e.g. AF_UNIX reader,
// inotify watcher, daemon supervisor). Wired to Engine::emit_host_event("host/<name>", ...)
// in cppsh-ade's GTK shell, or captured directly in unit tests.
using HostEventSink = std::function<void(std::string_view event, NativeValue payload)>;

struct HostOptions {
  // CLI --pike-bin (highest priority; empty means fall back to PIKE_BIN -> per-call pikeBin -> PATH).
  std::string pike_bin;
  std::string daemon_socket;
  bool external_daemon = false;
  // Optional per-module event sink shared across register_host_* calls.
  std::shared_ptr<HostEventSink> event_sink;
  // Optional shared bounded worker pool (created lazily when omitted).
  std::shared_ptr<HostWorkerPool> worker_pool;
};

// $XDG_RUNTIME_DIR/cppsh-ade/pike-<pid>.sock (fallback /tmp/cppsh-ade-$UID/pike-<pid>.sock).
[[nodiscard]] std::string default_daemon_socket_path();

// Binary discovery order: CLI --pike-bin -> PIKE_BIN env -> per-call pikeBin -> PATH lookup.
[[nodiscard]] std::string resolve_pike_binary(const HostOptions& options,
                                              const std::string& requested_bin = {});

struct ProbeOptions {
  std::string cwd;
  std::string pike_bin;
  std::string daemon_socket;
  bool external_daemon = false;
  bool refresh = false;
  bool offline = false;
  bool has_project_trust_override = false;
  bool project_trust_override = false;
};

// Owns the managed `pike daemon` child process, private AF_UNIX NDJSON connections,
// and background poll() reader thread. Safe to call from multiple threads; shutdown()
// (also invoked by the destructor) joins all IO threads and reaps the child (zero zombies).
class PikeHost {
 public:
  explicit PikeHost(HostOptions options);
  ~PikeHost();

  PikeHost(const PikeHost&) = delete;
  PikeHost& operator=(const PikeHost&) = delete;

  void set_event_sink(HostEventSink sink);
  void set_engine(cppsh::Engine* engine);
  void shutdown();

  // Schedules a blocking operation on the bounded host worker pool (never GTK/Engine thread).
  void enqueue(std::function<void()> task);
  [[nodiscard]] std::shared_ptr<HostWorkerPool> worker_pool() const;
  [[nodiscard]] HostOptions host_options() const;

  // Synchronous, blocking operations (invoked from host worker threads, never GTK main).
  NativeValue ensure_daemon(const HostOptions& overrides = {});
  NativeValue daemon_status(const HostOptions& overrides = {}) const;
  std::string probe(const ProbeOptions& opts = {});
  std::string list_workspace_sessions(const std::string& cwd, const HostOptions& overrides = {});
  int connect(const HostOptions& overrides = {});
  void send_line(int conn_id, const std::string& ndjson_line);
  void close(int conn_id);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// ---- host/git (safe argv git runner; blocking calls run on HostWorkerPool) ----

struct GitStatusEntry {
  std::string path;
  std::string orig_path;
  std::string index_status;
  std::string work_tree_status;
  std::optional<int64_t> additions;
  std::optional<int64_t> deletions;
};

struct GitDiffOptions {
  std::string cwd;
  std::string mode = "uncommitted";  // "uncommitted" | "branch"
  std::string base_branch;
  std::string path;
};

struct GitWorktreeInfo {
  std::string path;
  std::string branch;
  std::string head;
};

struct GitWorktreeAddOptions {
  std::string repo_cwd;
  std::string worktree_path;
  std::string new_branch;
  std::string base_ref;
};

struct GitWorktreeRemoveOptions {
  std::string repo_cwd;
  std::string worktree_path;
  bool force = false;
};

[[nodiscard]] bool git_is_repo(const std::string& cwd);
[[nodiscard]] std::optional<std::string> git_current_branch(const std::string& cwd);
[[nodiscard]] std::vector<std::string> git_list_branches(const std::string& cwd);
[[nodiscard]] std::vector<GitStatusEntry> git_status(const std::string& cwd);
[[nodiscard]] std::string git_diff(const GitDiffOptions& opts);
[[nodiscard]] std::vector<std::string> git_ls_files(const std::string& cwd, size_t limit = 0);
[[nodiscard]] std::vector<GitWorktreeInfo> git_worktree_list(const std::string& cwd);
GitWorktreeInfo git_worktree_add(const GitWorktreeAddOptions& opts);
void git_worktree_remove(const GitWorktreeRemoveOptions& opts);

void register_host_pike(NativeRegistry& registry, HostOptions options);
void register_host_pike(NativeRegistry& registry, std::shared_ptr<PikeHost> host);
void register_host_git(NativeRegistry& registry, HostOptions options);
void register_host_git(NativeRegistry& registry, std::shared_ptr<HostWorkerPool> pool);

// ---- host/fs (scoped I/O, inotify Pike config watcher, detached editor launch) ----

class FsHost {
 public:
  explicit FsHost(HostOptions options);
  ~FsHost();

  FsHost(const FsHost&) = delete;
  FsHost& operator=(const FsHost&) = delete;

  void set_event_sink(HostEventSink sink);
  void set_engine(cppsh::Engine* engine);
  void watch_pike_config();
  void shutdown();
  [[nodiscard]] std::shared_ptr<HostWorkerPool> worker_pool() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

void register_host_fs(NativeRegistry& registry, HostOptions options);
void register_host_fs(NativeRegistry& registry, std::shared_ptr<FsHost> host);

// Registers host/pike, host/git, and host/fs (each automatically exposes `on()`).
void register_host_modules(NativeRegistry& registry, HostOptions options);
void register_host_modules(NativeRegistry& registry, std::shared_ptr<PikeHost> pike_host);

// Structured DaemonStatus object matching docs/ade-pike-design.md Section 4.1.
[[nodiscard]] NativeValue make_daemon_status(const HostOptions& options);

}  // namespace cppsh::ade
