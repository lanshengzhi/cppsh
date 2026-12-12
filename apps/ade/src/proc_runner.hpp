#pragma once

// Shell-free POSIX subprocess helpers for cppsh-ade native host modules.
// All argv/envp arrays are prepared before fork(); the child performs only
// async-signal-safe syscalls before execv().

#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cppsh::ade {

// RAII file descriptor wrapper (internal to apps/ade).
class ScopedFd {
 public:
  ScopedFd() = default;
  explicit ScopedFd(int fd) : fd_(fd) {}
  ~ScopedFd();
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  ScopedFd(ScopedFd&& other) noexcept;
  ScopedFd& operator=(ScopedFd&& other) noexcept;

  [[nodiscard]] int get() const noexcept { return fd_; }
  [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }
  int release() noexcept;
  void reset(int fd = -1) noexcept;

 private:
  int fd_ = -1;
};

[[nodiscard]] std::string non_empty_env(const char* name);
[[nodiscard]] std::optional<std::string> find_in_path(std::string_view name);
[[nodiscard]] std::string trim_ascii(std::string_view s);
[[nodiscard]] std::string expand_tilde(std::string_view path);

struct ProcessResult {
  int exit_code = -1;
  bool signaled = false;
  int signal = 0;
  std::string out;
  std::string err;
};

struct RunProcessOptions {
  std::string cwd;
  std::chrono::milliseconds timeout{std::chrono::seconds(10)};
  size_t max_stdout_bytes = 4U * 1024U * 1024U;
  size_t max_stderr_bytes = 512U * 1024U;
  std::map<std::string, std::string> extra_env;
};

// Runs `argv` without a shell, capturing stdout/stderr up to the configured byte caps.
// Throws std::runtime_error on spawn failure, timeout, or output cap overflow.
// Always reaps the child (and kills its process group on timeout/overflow).
ProcessResult run_process(const std::vector<std::string>& argv, const RunProcessOptions& opts = {});

// Splits a user-supplied command string (e.g. $EDITOR) into argv tokens using
// shell-like quoting rules WITHOUT invoking a shell or expanding variables.
std::vector<std::string> split_command_line(std::string_view command);

// Launches a detached GUI/CLI process via double-fork + setsid so the child is
// reaped by init and never becomes a zombie in the host process. Verifies exec
// succeeded via a CLOEXEC error pipe and throws std::runtime_error otherwise.
void spawn_detached(const std::vector<std::string>& argv,
                    const std::string& cwd = {},
                    std::chrono::milliseconds exec_timeout = std::chrono::seconds(5));

}  // namespace cppsh::ade
