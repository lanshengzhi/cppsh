#include "proc_runner.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>

extern char** environ;

namespace cppsh::ade {

ScopedFd::~ScopedFd() { reset(); }
ScopedFd::ScopedFd(ScopedFd&& other) noexcept : fd_(other.release()) {}
ScopedFd& ScopedFd::operator=(ScopedFd&& other) noexcept {
  if (this != &other) reset(other.release());
  return *this;
}
int ScopedFd::release() noexcept {
  int out = fd_;
  fd_ = -1;
  return out;
}
void ScopedFd::reset(int fd) noexcept {
  if (fd_ >= 0) ::close(fd_);
  fd_ = fd;
}

std::string non_empty_env(const char* name) {
  const char* v = std::getenv(name);
  return (v && *v != '\0') ? std::string(v) : std::string{};
}

std::optional<std::string> find_in_path(std::string_view name) {
  if (name.empty()) return std::nullopt;
  if (name.find('/') != std::string_view::npos) {
    if (::access(std::string(name).c_str(), X_OK) == 0) return std::string(name);
    return std::nullopt;
  }
  const std::string path_env = non_empty_env("PATH");
  std::string_view paths = path_env.empty() ? std::string_view("/usr/local/bin:/usr/bin:/bin")
                                            : std::string_view(path_env);
  size_t start = 0;
  while (start <= paths.size()) {
    size_t colon = paths.find(':', start);
    std::string_view dir = paths.substr(
        start, colon == std::string_view::npos ? std::string_view::npos : colon - start);
    if (dir.empty()) dir = ".";
    std::string candidate = std::string(dir) + "/" + std::string(name);
    struct stat st{};
    if (::stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
        ::access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
    if (colon == std::string_view::npos) break;
    start = colon + 1;
  }
  return std::nullopt;
}

std::string trim_ascii(std::string_view s) {
  size_t first = 0;
  while (first < s.size() && (s[first] == ' ' || s[first] == '\t' || s[first] == '\r' || s[first] == '\n')) {
    ++first;
  }
  size_t last = s.size();
  while (last > first &&
         (s[last - 1] == ' ' || s[last - 1] == '\t' || s[last - 1] == '\r' || s[last - 1] == '\n')) {
    --last;
  }
  return std::string(s.substr(first, last - first));
}

std::string expand_tilde(std::string_view path) {
  if (path.empty()) return {};
  if (path == "~" || path.starts_with("~/")) {
    std::string home = non_empty_env("HOME");
    if (!home.empty()) {
      while (home.size() > 1 && home.back() == '/') home.pop_back();
      if (path.size() == 1) return home;
      return home + std::string(path.substr(1));
    }
  }
  return std::string(path);
}

namespace {

// Closes every fd >= 3 except `keep_fd`. Called only in the post-fork child.
int close_extra_fds(int keep_fd) noexcept {
  // Linux >= 5.9 close_range cannot skip keep_fd unless we dup keep_fd to 3 first
  // (when keep_fd != 3), then close_range(4, ~0U, 0).
  int saved = keep_fd;
  if (keep_fd != 3) {
    int duped = ::fcntl(keep_fd, F_DUPFD_CLOEXEC, 3);
    if (duped >= 0) {
      ::close(keep_fd);
      saved = duped;
    }
  }
  long rc = ::syscall(SYS_close_range, 4U, ~0U, 0U);
  if (rc == 0) return saved;
  // Fallback for older kernels.
  long max_fd = ::sysconf(_SC_OPEN_MAX);
  if (max_fd <= 0 || max_fd > 65536) max_fd = 65536;
  for (int fd = 4; fd < max_fd; ++fd) {
    ::close(fd);
  }
  return saved;
}

struct ChildFds {
  int stdin_fd = -1;
  int stdout_fd = -1;
  int stderr_fd = -1;
  int err_fd = -1;
};

[[noreturn]] void child_exec_or_die(const std::string& exe,
                                     std::vector<char*>& argv,
                                     std::vector<char*>& envp,
                                     const std::string& cwd,
                                     ChildFds fds) noexcept {
  if (fds.stdin_fd >= 0) {
    if (::dup2(fds.stdin_fd, STDIN_FILENO) < 0) {
      int e = errno;
      ssize_t r = ::write(fds.err_fd, &e, sizeof(e));
      (void)r;
      _exit(126);
    }
  }
  if (fds.stdout_fd >= 0 && ::dup2(fds.stdout_fd, STDOUT_FILENO) < 0) {
    int e = errno;
    ssize_t r = ::write(fds.err_fd, &e, sizeof(e));
    (void)r;
    _exit(126);
  }
  if (fds.stderr_fd >= 0 && ::dup2(fds.stderr_fd, STDERR_FILENO) < 0) {
    int e = errno;
    ssize_t r = ::write(fds.err_fd, &e, sizeof(e));
    (void)r;
    _exit(126);
  }
  if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
    int e = errno;
    ssize_t r = ::write(fds.err_fd, &e, sizeof(e));
    (void)r;
    _exit(126);
  }
  int err_out = close_extra_fds(fds.err_fd);
  ::execve(exe.c_str(), argv.data(), envp.data());
  int e = errno;
  ssize_t r = ::write(err_out, &e, sizeof(e));
  (void)r;
  _exit(127);
}

std::vector<std::string> build_envp_strings(const std::map<std::string, std::string>& overrides) {
  std::map<std::string, std::string> merged;
  for (char** e = environ; e && *e; ++e) {
    std::string_view entry(*e);
    size_t eq = entry.find('=');
    if (eq != std::string_view::npos) {
      merged[std::string(entry.substr(0, eq))] = std::string(entry.substr(eq + 1));
    }
  }
  for (const auto& [k, v] : overrides) merged[k] = v;

  std::vector<std::string> out;
  out.reserve(merged.size());
  for (const auto& [k, v] : merged) out.push_back(k + "=" + v);
  return out;
}

std::string format_errno(int err) { return std::strerror(err); }

void kill_and_reap(pid_t pid) noexcept {
  if (pid <= 0) return;
  ::kill(-pid, SIGKILL);
  ::kill(pid, SIGKILL);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
}

}  // namespace

ProcessResult run_process(const std::vector<std::string>& argv, const RunProcessOptions& opts) {
  if (argv.empty() || argv[0].empty()) {
    throw std::runtime_error("run_process requires a non-empty argv[0]");
  }
  auto exe = find_in_path(argv[0]);
  if (!exe) throw std::runtime_error("Executable not found: " + argv[0]);

  std::vector<std::string> env_strings =
      build_envp_strings(opts.extra_env);
  std::vector<char*> envp;
  envp.reserve(env_strings.size() + 1);
  for (auto& s : env_strings) envp.push_back(s.data());
  envp.push_back(nullptr);

  std::vector<std::string> args_storage = argv;
  std::vector<char*> raw_argv;
  raw_argv.reserve(args_storage.size() + 1);
  for (auto& s : args_storage) raw_argv.push_back(s.data());
  raw_argv.push_back(nullptr);

  int out_pipe[2]{-1, -1};
  int err_pipe[2]{-1, -1};
  int exec_pipe[2]{-1, -1};
  if (::pipe2(out_pipe, O_CLOEXEC | O_NONBLOCK) != 0 ||
      ::pipe2(err_pipe, O_CLOEXEC | O_NONBLOCK) != 0 ||
      ::pipe2(exec_pipe, O_CLOEXEC) != 0) {
    int e = errno;
    if (out_pipe[0] >= 0) ::close(out_pipe[0]);
    if (out_pipe[1] >= 0) ::close(out_pipe[1]);
    if (err_pipe[0] >= 0) ::close(err_pipe[0]);
    if (err_pipe[1] >= 0) ::close(err_pipe[1]);
    if (exec_pipe[0] >= 0) ::close(exec_pipe[0]);
    if (exec_pipe[1] >= 0) ::close(exec_pipe[1]);
    throw std::runtime_error(std::string("pipe2 failed: ") + format_errno(e));
  }

  ScopedFd out_rd(out_pipe[0]);
  ScopedFd out_wr(out_pipe[1]);
  ScopedFd err_rd(err_pipe[0]);
  ScopedFd err_wr(err_pipe[1]);
  ScopedFd exec_rd(exec_pipe[0]);
  ScopedFd exec_wr(exec_pipe[1]);
  ScopedFd devnull(::open("/dev/null", O_RDWR | O_CLOEXEC));

  pid_t pid = ::fork();
  if (pid < 0) {
    throw std::runtime_error(std::string("fork failed: ") + format_errno(errno));
  }
  if (pid == 0) {
    ::setpgid(0, 0);
    out_rd.reset();
    err_rd.reset();
    exec_rd.reset();
    child_exec_or_die(*exe,
                      raw_argv,
                      envp,
                      opts.cwd,
                      ChildFds{devnull.get(), out_wr.get(), err_wr.get(), exec_wr.get()});
  }

  out_wr.reset();
  err_wr.reset();
  exec_wr.reset();

  ProcessResult result;
  result.out.reserve(4096);
  result.err.reserve(1024);
  bool out_open = true;
  bool err_open = true;
  bool exec_open = true;
  int exec_errno = 0;
  const auto deadline = std::chrono::steady_clock::now() + opts.timeout;
  char buf[16384];

  auto drain_fd = [&](int fd, std::string& dst, size_t cap, bool& open_flag) -> bool {
    for (;;) {
      ssize_t n = ::read(fd, buf, sizeof(buf));
      if (n > 0) {
        size_t count = static_cast<size_t>(n);
        if (dst.size() + count > cap) {
          kill_and_reap(pid);
          throw std::runtime_error("Subprocess output exceeded byte cap (" +
                                   std::to_string(cap) + " bytes)");
        }
        dst.append(buf, count);
        continue;
      }
      if (n == 0) {
        open_flag = false;
        return true;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
      open_flag = false;
      return true;
    }
  };

  for (;;) {
    if (!out_open && !err_open && !exec_open) break;
    auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                              std::chrono::steady_clock::now());
    if (remaining.count() <= 0) {
      kill_and_reap(pid);
      throw std::runtime_error("Subprocess timed out after " +
                               std::to_string(opts.timeout.count()) + " ms");
    }
    pollfd fds[3]{};
    nfds_t nfds = 0;
    int out_idx = -1, err_idx = -1, exec_idx = -1;
    if (out_open) {
      out_idx = static_cast<int>(nfds++);
      fds[out_idx] = pollfd{out_rd.get(), POLLIN, 0};
    }
    if (err_open) {
      err_idx = static_cast<int>(nfds++);
      fds[err_idx] = pollfd{err_rd.get(), POLLIN, 0};
    }
    if (exec_open) {
      exec_idx = static_cast<int>(nfds++);
      fds[exec_idx] = pollfd{exec_rd.get(), POLLIN, 0};
    }

    int pr = ::poll(fds, nfds, static_cast<int>(remaining.count()));
    if (pr < 0) {
      if (errno == EINTR) continue;
      kill_and_reap(pid);
      throw std::runtime_error(std::string("poll failed: ") + format_errno(errno));
    }
    if (pr == 0) {
      kill_and_reap(pid);
      throw std::runtime_error("Subprocess timed out after " +
                               std::to_string(opts.timeout.count()) + " ms");
    }
    if (out_idx >= 0 && (fds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
      drain_fd(out_rd.get(), result.out, opts.max_stdout_bytes, out_open);
    }
    if (err_idx >= 0 && (fds[err_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
      drain_fd(err_rd.get(), result.err, opts.max_stderr_bytes, err_open);
    }
    if (exec_idx >= 0 && (fds[exec_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
      int child_err = 0;
      ssize_t n = ::read(exec_rd.get(), &child_err, sizeof(child_err));
      if (n == static_cast<ssize_t>(sizeof(child_err))) {
        exec_errno = child_err;
      }
      if (n >= 0) exec_open = false;
    }
  }

  int status = 0;
  pid_t wr = 0;
  do {
    wr = ::waitpid(pid, &status, 0);
  } while (wr < 0 && errno == EINTR);
  if (wr < 0) {
    throw std::runtime_error(std::string("waitpid failed: ") + format_errno(errno));
  }

  if (exec_errno != 0) {
    throw std::runtime_error("Failed to start '" + argv[0] + "' in '" + opts.cwd +
                             "': " + format_errno(exec_errno));
  }
  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.signaled = true;
    result.signal = WTERMSIG(status);
    result.exit_code = 128 + result.signal;
  }
  return result;
}

std::vector<std::string> split_command_line(std::string_view command) {
  std::vector<std::string> out;
  std::string cur;
  bool has_token = false;
  char quote = '\0';
  for (size_t i = 0; i < command.size(); ++i) {
    char c = command[i];
    if (quote != '\0') {
      if (c == quote) {
        quote = '\0';
      } else if (c == '\\' && quote == '"' && i + 1 < command.size() &&
                 (command[i + 1] == '"' || command[i + 1] == '\\' || command[i + 1] == '$' ||
                  command[i + 1] == '`')) {
        cur.push_back(command[++i]);
      } else {
        cur.push_back(c);
      }
      has_token = true;
      continue;
    }
    if (c == '\'' || c == '"') {
      quote = c;
      has_token = true;
    } else if (c == '\\' && i + 1 < command.size()) {
      cur.push_back(command[++i]);
      has_token = true;
    } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      if (has_token) {
        out.push_back(std::move(cur));
        cur.clear();
        has_token = false;
      }
    } else {
      cur.push_back(c);
      has_token = true;
    }
  }
  if (has_token) out.push_back(std::move(cur));
  return out;
}

void spawn_detached(const std::vector<std::string>& argv,
                    const std::string& cwd,
                    std::chrono::milliseconds exec_timeout) {
  if (argv.empty() || argv[0].empty()) {
    throw std::runtime_error("spawn_detached requires a non-empty argv[0]");
  }
  auto exe = find_in_path(argv[0]);
  if (!exe) throw std::runtime_error("Editor executable not found: " + argv[0]);

  std::vector<std::string> env_strings = build_envp_strings({});
  std::vector<char*> envp;
  envp.reserve(env_strings.size() + 1);
  for (auto& s : env_strings) envp.push_back(s.data());
  envp.push_back(nullptr);

  std::vector<std::string> args_storage = argv;
  std::vector<char*> raw_argv;
  raw_argv.reserve(args_storage.size() + 1);
  for (auto& s : args_storage) raw_argv.push_back(s.data());
  raw_argv.push_back(nullptr);

  int exec_pipe[2]{-1, -1};
  if (::pipe2(exec_pipe, O_CLOEXEC) != 0) {
    throw std::runtime_error(std::string("pipe2 failed: ") + format_errno(errno));
  }
  ScopedFd exec_rd(exec_pipe[0]);
  ScopedFd exec_wr(exec_pipe[1]);
  ScopedFd devnull(::open("/dev/null", O_RDWR | O_CLOEXEC));

  pid_t child = ::fork();
  if (child < 0) {
    throw std::runtime_error(std::string("fork failed: ") + format_errno(errno));
  }
  if (child == 0) {
    // First child: become session leader, then fork so grandchild is reparented to init.
    if (::setsid() < 0) {
      int e = errno;
      ssize_t r = ::write(exec_wr.get(), &e, sizeof(e));
      (void)r;
      _exit(126);
    }
    exec_rd.reset();
    pid_t grandchild = ::fork();
    if (grandchild < 0) {
      int e = errno;
      ssize_t r = ::write(exec_wr.get(), &e, sizeof(e));
      (void)r;
      _exit(126);
    }
    if (grandchild == 0) {
      child_exec_or_die(*exe,
                        raw_argv,
                        envp,
                        cwd,
                        ChildFds{devnull.get(), devnull.get(), devnull.get(), exec_wr.get()});
    }
    _exit(0);
  }

  exec_wr.reset();
  int status = 0;
  while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }

  auto deadline = std::chrono::steady_clock::now() + exec_timeout;
  int exec_errno = 0;
  for (;;) {
    auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (rem.count() <= 0) break;
    pollfd pfd{exec_rd.get(), POLLIN, 0};
    int pr = ::poll(&pfd, 1, static_cast<int>(rem.count()));
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (pr == 0) break;
    ssize_t n = ::read(exec_rd.get(), &exec_errno, sizeof(exec_errno));
    if (n == static_cast<ssize_t>(sizeof(exec_errno))) {
      throw std::runtime_error("Failed to launch '" + argv[0] + "': " + format_errno(exec_errno));
    }
    break;  // EOF: execve succeeded and closed the CLOEXEC pipe.
  }
}

}  // namespace cppsh::ade
