#include "ade_host.hpp"

#include "cppsh/engine/engine.hpp"
#include "json_lite.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace cppsh::ade {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using json::Value;

constexpr int kMaxSessions = 32;
constexpr const char* kIdleTtl = "30m";
constexpr auto kDaemonStartupTimeout = std::chrono::seconds(10);
constexpr auto kShutdownGrace = std::chrono::milliseconds(1500);
constexpr auto kTermGrace = std::chrono::milliseconds(500);
constexpr auto kConnectTimeout = std::chrono::milliseconds(5000);
constexpr auto kControlRpcTimeout = std::chrono::milliseconds(15000);
constexpr size_t kMaxNdjsonLineBytes = 64U * 1024U * 1024U;
constexpr size_t kMaxProbeBytes = 32U * 1024U * 1024U;

class Fd {
 public:
  Fd() = default;
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() {
    if (fd_ >= 0) ::close(fd_);
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Fd& operator=(Fd&& other) noexcept {
    if (this != &other) {
      reset(std::exchange(other.fd_, -1));
    }
    return *this;
  }
  [[nodiscard]] int get() const noexcept { return fd_; }
  [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }
  int release() noexcept { return std::exchange(fd_, -1); }
  void reset(int fd = -1) noexcept {
    if (fd_ >= 0) ::close(fd_);
    fd_ = fd;
  }

 private:
  int fd_ = -1;
};

[[nodiscard]] std::string trim_crlf(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}

[[nodiscard]] std::string normalize_cwd(std::string_view cwd) {
  std::error_code ec;
  fs::path p = cwd.empty() ? fs::current_path(ec) : fs::path(std::string(cwd));
  if (p.empty()) p = "/";
  p = p.lexically_normal();
  std::string s = p.string();
  while (s.size() > 1 && s.back() == '/') s.pop_back();
  return s;
}

[[nodiscard]] bool paths_equal(std::string_view a, std::string_view b) {
  if (a.empty() || b.empty()) return false;
  std::error_code ec1, ec2;
  auto ca = fs::weakly_canonical(fs::path(std::string(a)), ec1);
  auto cb = fs::weakly_canonical(fs::path(std::string(b)), ec2);
  if (!ec1 && !ec2) return ca == cb;
  return normalize_cwd(a) == normalize_cwd(b);
}

[[nodiscard]] std::optional<std::string> find_in_path(std::string_view name) {
  if (name.empty()) return std::nullopt;
  if (name.find('/') != std::string_view::npos) {
    if (::access(std::string(name).c_str(), X_OK) == 0) return std::string(name);
    return std::nullopt;
  }
  const char* path_env = std::getenv("PATH");
  std::string_view paths = path_env && *path_env ? path_env : "/usr/local/bin:/usr/bin:/bin";
  size_t start = 0;
  while (start <= paths.size()) {
    size_t colon = paths.find(':', start);
    std::string_view dir = paths.substr(
        start, colon == std::string_view::npos ? std::string_view::npos : colon - start);
    if (dir.empty()) dir = ".";
    fs::path candidate = fs::path(std::string(dir)) / std::string(name);
    struct stat st{};
    if (::stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
        ::access(candidate.c_str(), X_OK) == 0) {
      return candidate.string();
    }
    if (colon == std::string_view::npos) break;
    start = colon + 1;
  }
  return std::nullopt;
}

[[nodiscard]] std::string non_empty_env(const char* name) {
  const char* v = std::getenv(name);
  return (v && *v != '\0') ? std::string(v) : std::string{};
}

[[nodiscard]] HostOptions merge_options(const HostOptions& base, const HostOptions& over) {
  HostOptions out = base;
  if (!over.pike_bin.empty()) out.pike_bin = over.pike_bin;
  if (!over.daemon_socket.empty()) {
    out.daemon_socket = over.daemon_socket;
    out.external_daemon = true;
  } else if (over.external_daemon) {
    out.external_daemon = true;
  }
  if (over.event_sink) out.event_sink = over.event_sink;
  return out;
}

[[nodiscard]] HostOptions options_from_args(const HostOptions& base,
                                            std::span<const NativeValue> args) {
  HostOptions over;
  if (!args.empty() && args[0].is_object()) {
    const auto& obj = args[0].as_object();
    if (auto it = obj.find("pikeBin"); it != obj.end() && it->second.is_string()) {
      over.pike_bin = it->second.as_string();
    }
    if (auto it = obj.find("daemonSocket"); it != obj.end() && it->second.is_string() &&
        !it->second.as_string().empty()) {
      over.daemon_socket = it->second.as_string();
      over.external_daemon = true;
    }
  }
  return merge_options(base, over);
}

[[nodiscard]] ProbeOptions probe_options_from_args(std::span<const NativeValue> args) {
  ProbeOptions over;
  if (!args.empty() && args[0].is_object()) {
    const auto& obj = args[0].as_object();
    if (auto it = obj.find("cwd"); it != obj.end() && it->second.is_string()) {
      over.cwd = it->second.as_string();
    }
    if (auto it = obj.find("refresh"); it != obj.end() && it->second.is_bool()) {
      over.refresh = it->second.as_bool();
    }
    if (auto it = obj.find("offline"); it != obj.end() && it->second.is_bool()) {
      over.offline = it->second.as_bool();
    }
    if (auto it = obj.find("projectTrustOverride"); it != obj.end() && it->second.is_bool()) {
      over.has_project_trust_override = true;
      over.project_trust_override = it->second.as_bool();
    }
    if (auto it = obj.find("pikeBin"); it != obj.end() && it->second.is_string()) {
      over.pike_bin = it->second.as_string();
    }
    if (auto it = obj.find("daemonSocket"); it != obj.end() && it->second.is_string() &&
        !it->second.as_string().empty()) {
      over.daemon_socket = it->second.as_string();
      over.external_daemon = true;
    }
  }
  return over;
}

[[nodiscard]] std::string encode_session_dir_name(std::string_view cwd) {
  std::string norm = normalize_cwd(cwd);
  std::string_view trimmed = norm;
  if (!trimmed.empty() && trimmed.front() == '/') trimmed.remove_prefix(1);
  std::string out = "--";
  out.reserve(trimmed.size() + 4);
  for (char c : trimmed) {
    out.push_back((c == '/' || c == '\\' || c == ':') ? '-' : c);
  }
  out += "--";
  return out;
}

[[nodiscard]] fs::path resolve_pike_data_dir() {
  if (std::string v = non_empty_env("PIKE_DATA_DIR"); !v.empty()) return fs::path(v);
  if (std::string v = non_empty_env("PIKE_AGENT_DIR"); !v.empty()) return fs::path(v);
  if (std::string v = non_empty_env("XDG_DATA_HOME"); !v.empty()) return fs::path(v) / "pike";
  if (std::string home = non_empty_env("HOME"); !home.empty()) {
    return fs::path(home) / ".local" / "share" / "pike";
  }
  return {};
}

[[nodiscard]] std::optional<std::string> extract_quoted_field(std::string_view prefix,
                                                              std::string_view needle) {
  size_t pos = prefix.find(needle);
  if (pos == std::string_view::npos) return std::nullopt;
  pos += needle.size();
  std::string out;
  for (size_t i = pos; i < prefix.size(); ++i) {
    char c = prefix[i];
    if (c == '"') return out;
    if (c == '\\' && i + 1 < prefix.size()) {
      char next = prefix[++i];
      if (next == 'n') out.push_back('\n');
      else if (next == 'r') out.push_back('\r');
      else if (next == 't') out.push_back('\t');
      else out.push_back(next);
    } else {
      out.push_back(c);
    }
  }
  return std::nullopt;
}

[[nodiscard]] std::string sanitize_title(std::string_view text, size_t max_len = 80) {
  std::string out;
  out.reserve(std::min(text.size(), max_len));
  bool in_space = true;
  for (unsigned char c : text) {
    if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
      if (!in_space && !out.empty()) out.push_back(' ');
      in_space = true;
      continue;
    }
    if (c < 0x20) continue;
    out.push_back(static_cast<char>(c));
    in_space = false;
    if (out.size() >= max_len) break;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

[[nodiscard]] int64_t parse_iso_ms(std::string_view ts) {
  if (ts.size() < 19) return 0;
  auto num = [&](size_t off, size_t len) -> int {
    int v = 0;
    for (size_t i = off; i < off + len; ++i) {
      if (ts[i] < '0' || ts[i] > '9') return -1;
      v = v * 10 + (ts[i] - '0');
    }
    return v;
  };
  const int year = num(0, 4);
  const int mon = num(5, 2);
  const int day = num(8, 2);
  const int hour = num(11, 2);
  const int min = num(14, 2);
  const int sec = num(17, 2);
  if (year < 1970 || mon < 1 || day < 1 || hour < 0 || min < 0 || sec < 0) return 0;
  auto days_from_civil = [](int y, int m, int d) -> int64_t {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
  };
  int64_t ms = ((days_from_civil(year, mon, day) * 24 + hour) * 60 + min) * 60000 + sec * 1000;
  if (ts.size() >= 23 && ts[19] == '.') {
    int frac = num(20, 3);
    if (frac >= 0) ms += frac;
  }
  return ms;
}

[[nodiscard]] Fd connect_unix_socket(const std::string& socket_path,
                                     std::chrono::milliseconds timeout) {
  if (socket_path.empty()) {
    throw std::runtime_error("Pike daemon socket path is empty");
  }
  if (socket_path.size() >= sizeof(sockaddr_un{}.sun_path)) {
    throw std::runtime_error("Pike daemon socket path exceeds AF_UNIX sun_path limit: " +
                             socket_path);
  }
  Fd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!fd) {
    throw std::runtime_error(std::string("socket(AF_UNIX) failed: ") + std::strerror(errno));
  }
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, socket_path.data(), socket_path.size());
  addr.sun_path[socket_path.size()] = '\0';

  int rc = ::connect(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  if (rc != 0) {
    if (errno != EINPROGRESS && errno != EAGAIN) {
      throw std::runtime_error("Could not connect to Pike daemon socket '" + socket_path +
                               "': " + std::strerror(errno));
    }
    pollfd pfd{fd.get(), POLLOUT, 0};
    const auto deadline = Clock::now() + timeout;
    for (;;) {
      auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
      if (remaining.count() <= 0) {
        throw std::runtime_error("Timed out connecting to Pike daemon socket '" + socket_path + "'");
      }
      int pr = ::poll(&pfd, 1, static_cast<int>(remaining.count()));
      if (pr < 0) {
        if (errno == EINTR) continue;
        throw std::runtime_error(std::string("poll(connect) failed: ") + std::strerror(errno));
      }
      if (pr == 0) {
        throw std::runtime_error("Timed out connecting to Pike daemon socket '" + socket_path + "'");
      }
      int so_err = 0;
      socklen_t len = sizeof(so_err);
      if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &so_err, &len) != 0 || so_err != 0) {
        throw std::runtime_error("Could not connect to Pike daemon socket '" + socket_path +
                                 "': " + std::strerror(so_err ? so_err : errno));
      }
      break;
    }
  }
  return fd;
}

void write_all_fd(int fd, std::string_view data, Clock::time_point deadline) {
  size_t sent = 0;
  while (sent < data.size()) {
    ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (n > 0) {
      sent += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
      if (rem.count() <= 0) throw std::runtime_error("Timed out writing to Pike daemon socket");
      pollfd pfd{fd, POLLOUT, 0};
      int pr = ::poll(&pfd, 1, static_cast<int>(rem.count()));
      if (pr < 0 && errno == EINTR) continue;
      if (pr <= 0) throw std::runtime_error("Timed out writing to Pike daemon socket");
      continue;
    }
    throw std::runtime_error(std::string("Failed to write to Pike socket: ") +
                             std::strerror(n == 0 ? EPIPE : errno));
  }
}

[[nodiscard]] std::string read_line_fd(int fd,
                                       Clock::time_point deadline,
                                       size_t max_bytes = kMaxProbeBytes) {
  std::string buf;
  char chunk[16384];
  for (;;) {
    auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
    if (rem.count() <= 0) throw std::runtime_error("Timed out waiting for Pike daemon response");
    pollfd pfd{fd, POLLIN, 0};
    int pr = ::poll(&pfd, 1, static_cast<int>(rem.count()));
    if (pr < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error(std::string("poll(read) failed: ") + std::strerror(errno));
    }
    if (pr == 0) throw std::runtime_error("Timed out waiting for Pike daemon response");
    ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
    if (n > 0) {
      const char* nl =
          static_cast<const char*>(std::memchr(chunk, '\n', static_cast<size_t>(n)));
      if (nl) {
        buf.append(chunk, static_cast<size_t>(nl - chunk));
        return trim_crlf(std::move(buf));
      }
      buf.append(chunk, static_cast<size_t>(n));
      if (buf.size() > max_bytes) throw std::runtime_error("Pike daemon response exceeds limit");
      continue;
    }
    if (n == 0) {
      if (!buf.empty()) return trim_crlf(std::move(buf));
      throw std::runtime_error("Pike daemon socket closed before responding");
    }
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
    throw std::runtime_error(std::string("Failed to read from Pike socket: ") +
                             std::strerror(errno));
  }
}

std::atomic<uint64_t> g_rpc_seq{0};

[[nodiscard]] Value control_rpc(const std::string& socket_path,
                                std::string_view command,
                                const Value& params,
                                std::chrono::milliseconds timeout,
                                std::string_view id_prefix = "cppsh-ade") {
  const auto deadline = Clock::now() + timeout;
  Fd fd = connect_unix_socket(socket_path, timeout);
  const std::string id = std::string(id_prefix) + "-" + std::to_string(++g_rpc_seq);
  Value req = Value::object();
  req["type"] = Value("request");
  req["id"] = Value(id);
  req["command"] = Value(command);
  if (!params.is_null()) req["params"] = params;
  std::string wire = req.dump();
  wire.push_back('\n');
  write_all_fd(fd.get(), wire, deadline);
  const std::string line = read_line_fd(fd.get(), deadline);
  Value resp;
  std::string err;
  if (!json::parse(line, resp, &err) || !resp.is_object()) {
    throw std::runtime_error("Invalid JSON response from Pike daemon: " + err);
  }
  const Value* success = resp.find("success");
  if (!success || !success->as_bool(false)) {
    const auto* e = resp.find("error");
    const auto* ec = resp.find("error_code");
    std::string msg = "Pike daemon '" + std::string(command) + "' failed";
    if (ec && ec->is_string()) msg += " (" + ec->str + ")";
    if (e && e->is_string()) msg += ": " + e->str;
    throw std::runtime_error(msg);
  }
  return resp;
}

[[nodiscard]] Value extract_probe_data(const Value& resp) {
  const Value* data = resp.find("data");
  if (!data || !data->is_object()) {
    throw std::runtime_error("Pike daemon_probe returned invalid data payload");
  }
  return *data;
}

[[nodiscard]] std::string run_probe_subprocess(const std::string& bin, const ProbeOptions& opts) {
  int out_pipe[2]{-1, -1};
  if (::pipe2(out_pipe, O_CLOEXEC) != 0) {
    throw std::runtime_error(std::string("pipe2 failed: ") + std::strerror(errno));
  }
  Fd read_end(out_pipe[0]);
  Fd write_end(out_pipe[1]);

  pid_t pid = ::fork();
  if (pid < 0) {
    throw std::runtime_error(std::string("fork failed: ") + std::strerror(errno));
  }
  if (pid == 0) {
    ::dup2(write_end.get(), STDOUT_FILENO);
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) ::close(devnull);
    }
    read_end.reset();
    write_end.reset();

    std::vector<std::string> args{bin, "probe", "--json"};
    if (opts.refresh) args.emplace_back("--refresh");
    if (opts.offline) args.emplace_back("--offline");
    if (!opts.cwd.empty()) {
      args.emplace_back("--cwd");
      args.push_back(opts.cwd);
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    if (bin.find('/') != std::string::npos) {
      ::execv(bin.c_str(), argv.data());
    } else {
      ::execvp(bin.c_str(), argv.data());
    }
    _exit(127);
  }

  write_end.reset();
  std::string output;
  char buf[16384];
  const auto deadline = Clock::now() + std::chrono::seconds(20);
  bool eof = false;
  while (!eof) {
    auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
    if (rem.count() <= 0) break;
    pollfd pfd{read_end.get(), POLLIN, 0};
    int pr = ::poll(&pfd, 1, static_cast<int>(rem.count()));
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (pr == 0) break;
    ssize_t n = ::read(read_end.get(), buf, sizeof(buf));
    if (n > 0) {
      if (output.size() + static_cast<size_t>(n) > kMaxProbeBytes) break;
      output.append(buf, static_cast<size_t>(n));
    } else if (n == 0) {
      eof = true;
    } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
      break;
    }
  }

  int status = 0;
  bool reaped = false;
  const auto wait_deadline = std::min(deadline, Clock::now() + std::chrono::milliseconds(500));
  while (Clock::now() < wait_deadline) {
    pid_t r = ::waitpid(pid, &status, WNOHANG);
    if (r == pid || (r < 0 && errno != EINTR)) {
      reaped = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (!reaped) {
    ::kill(pid, SIGKILL);
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    throw std::runtime_error("Timed out running one-shot pike probe --json");
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    throw std::runtime_error("pike probe --json exited with status " + std::to_string(status));
  }
  Value parsed;
  std::string err;
  if (!json::parse(output, parsed, &err) || !parsed.is_object()) {
    throw std::runtime_error("pike probe --json returned invalid JSON: " + err);
  }
  return output;
}

struct SessionSummaryRow {
  std::string session_id;
  std::string key;
  std::string path;
  std::string cwd;
  std::string parent_session;
  std::string name;
  std::string first_message;
  std::string title;
  int64_t created_ms = 0;
  int64_t updated_ms = 0;
  int64_t record_count = 0;
  int64_t message_count = 0;
  bool is_streaming = false;
  bool attached = false;
  bool hosted = false;
};

[[nodiscard]] std::optional<SessionSummaryRow> read_session_summary(const fs::path& path,
                                                                    std::string_view filter_cwd) {
  Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (!fd) return std::nullopt;
  struct stat st{};
  if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) return std::nullopt;

  SessionSummaryRow row;
  row.path = path.string();
  std::string pending;
  char buf[32768];
  bool saw_header = false;
  int64_t mtime_ms =
      static_cast<int64_t>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
  size_t bytes_scanned = 0;
  bool need_first_user = true;

  auto process_line = [&](std::string_view raw) {
    std::string_view line = raw;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
    if (line.empty()) return;
    if (!saw_header) {
      Value hdr;
      if (!json::parse(line, hdr) || !hdr.is_object()) return;
      const auto* type = hdr.find("type");
      const auto* id = hdr.find("id");
      if (!type || type->as_string() != "session" || !id || id->as_string().empty()) return;
      saw_header = true;
      row.session_id = id->str;
      if (const auto* c = hdr.find("cwd"); c && c->is_string()) row.cwd = c->str;
      if (const auto* p = hdr.find("parent_session"); p && p->is_string()) {
        row.parent_session = p->str;
      }
      if (const auto* t = hdr.find("timestamp"); t && t->is_string()) {
        row.created_ms = parse_iso_ms(t->str);
        row.updated_ms = row.created_ms;
      }
      return;
    }
    if (line.size() < 16 || line.front() != '{') return;
    std::string_view prefix = line.substr(0, std::min<size_t>(line.size(), 320));
    auto id = extract_quoted_field(prefix, "\"id\":\"");
    if (!id || id->empty()) return;
    ++row.record_count;
    if (auto ts = extract_quoted_field(prefix, "\"timestamp\":\""); ts && !ts->empty()) {
      int64_t ms = parse_iso_ms(*ts);
      if (ms > row.updated_ms) row.updated_ms = ms;
    }
    auto type = extract_quoted_field(prefix, "\"type\":\"");
    if (!type) return;
    if (*type == "user" || *type == "assistant" || *type == "tool_result" ||
        *type == "user_bash") {
      ++row.message_count;
    }
    if (need_first_user && *type == "user") {
      Value doc;
      if (json::parse(line, doc) && doc.is_object()) {
        if (const auto* t = doc.find("text"); t && t->is_string()) {
          row.first_message = sanitize_title(t->str);
          need_first_user = row.first_message.empty();
        }
      }
    } else if (*type == "session_info") {
      Value doc;
      if (json::parse(line, doc) && doc.is_object()) {
        if (const auto* n = doc.find("name"); n && n->is_string()) {
          row.name = sanitize_title(n->str);
        }
      }
    }
  };

  while (bytes_scanned < 64U * 1024U * 1024U) {
    ssize_t n = ::read(fd.get(), buf, sizeof(buf));
    if (n < 0) {
      if (errno == EINTR) continue;
      return std::nullopt;
    }
    if (n == 0) break;
    bytes_scanned += static_cast<size_t>(n);
    pending.append(buf, static_cast<size_t>(n));
    size_t start = 0;
    for (;;) {
      size_t nl = pending.find('\n', start);
      if (nl == std::string::npos) break;
      process_line(std::string_view(pending).substr(start, nl - start));
      start = nl + 1;
    }
    if (start > 0) pending.erase(0, start);
    if (pending.size() > 4U * 1024U * 1024U) pending.clear();
  }
  if (!pending.empty()) process_line(pending);

  if (!saw_header) return std::nullopt;
  if (!filter_cwd.empty() && !paths_equal(row.cwd, filter_cwd)) return std::nullopt;
  if (row.created_ms == 0) row.created_ms = mtime_ms;
  if (row.updated_ms == 0) row.updated_ms = std::max(row.created_ms, mtime_ms);
  row.title = !row.name.empty()
                  ? row.name
                  : (!row.first_message.empty() ? row.first_message : "Untitled Pike session");
  return row;
}

}  // namespace

std::string default_daemon_socket_path() {
  const std::string pid = std::to_string(static_cast<long long>(::getpid()));
  if (const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
      runtime_dir && *runtime_dir != '\0') {
    return (fs::path(runtime_dir) / "cppsh-ade" / ("pike-" + pid + ".sock")).string();
  }
  return "/tmp/cppsh-ade-" + std::to_string(static_cast<long long>(::getuid())) +
         "/pike-" + pid + ".sock";
}

std::string resolve_pike_binary(const HostOptions& options, const std::string& requested_bin) {
  if (!options.pike_bin.empty()) {
    if (auto found = find_in_path(options.pike_bin)) return *found;
    return options.pike_bin;
  }
  if (const char* env_bin = std::getenv("PIKE_BIN"); env_bin && *env_bin != '\0') {
    if (auto found = find_in_path(env_bin)) return *found;
    return env_bin;
  }
  if (!requested_bin.empty()) {
    if (auto found = find_in_path(requested_bin)) return *found;
    return requested_bin;
  }
  if (auto found = find_in_path("pike")) return *found;
  return "pike";
}

NativeValue make_daemon_status(const HostOptions& options) {
  const std::string socket_path =
      options.daemon_socket.empty() ? default_daemon_socket_path() : options.daemon_socket;
  std::error_code ec;
  bool running = options.external_daemon && fs::exists(socket_path, ec);

  NativeValue::Object status;
  status["running"] = running;
  status["managed"] = !options.external_daemon;
  status["socketPath"] = socket_path;
  status["pikeBin"] = resolve_pike_binary(options);
  std::error_code cwd_ec;
  status["hostCwd"] = fs::current_path(cwd_ec).string();
  return NativeValue(std::move(status));
}

struct PikeHost::Impl {
  struct Connection {
    Fd fd;
    int id = 0;
    std::atomic<bool> closed{false};
    // Only touched by io_loop() while not closed; protected by mu_ on registration.
    std::string read_buf;
  };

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

  void emit(std::string_view event, NativeValue payload) {
    HostEventSink sink;
    cppsh::Engine* engine = nullptr;
    {
      std::lock_guard lock(mu_);
      sink = event_sink_;
      engine = engine_;
    }
    if (sink) {
      sink(event, std::move(payload));
    } else if (engine) {
      engine->emit_host_event("host/pike", std::string(event), std::move(payload));
    }
  }

  NativeValue daemon_status_locked() const {
    NativeValue::Object st;
    st["running"] = managed_pid_ > 0 || external_running_;
    st["managed"] = !external_mode_;
    st["socketPath"] = socket_path_.empty() ? default_daemon_socket_path() : socket_path_;
    st["pikeBin"] = resolved_bin_;
    std::error_code ec;
    st["hostCwd"] = fs::current_path(ec).string();
    if (managed_pid_ > 0) st["pid"] = static_cast<double>(managed_pid_);
    return NativeValue(std::move(st));
  }

  void emit_status() { emit("daemon_status", daemon_status_locked()); }

  NativeValue ensure_daemon(const HostOptions& overrides) {
    std::lock_guard lock(daemon_mu_);
    {
      std::lock_guard g(mu_);
      if (shutting_down_) throw std::runtime_error("host/pike has been shut down");
    }
    const std::string requested = overrides.pike_bin;
    HostOptions eff = merge_options(options_, overrides);
    if (eff.daemon_socket.empty()) {
      if (const char* env_sock = std::getenv("PIKE_DAEMON_SOCKET"); env_sock && *env_sock != '\0') {
        eff.daemon_socket = env_sock;
        eff.external_daemon = true;
      }
    }
    resolved_bin_ = resolve_pike_binary(options_, requested);

    if (!eff.daemon_socket.empty()) {
      external_mode_ = true;
      socket_path_ = eff.daemon_socket;
      (void)control_rpc(socket_path_, "daemon_ping", Value(nullptr),
                        std::chrono::milliseconds(2500));
      external_running_ = true;
      NativeValue st = daemon_status_locked();
      emit("daemon_status", st);
      return st;
    }

    if (managed_pid_ > 0) {
      int status = 0;
      pid_t r = ::waitpid(managed_pid_, &status, WNOHANG);
      if (r == 0) {
        try {
          (void)control_rpc(socket_path_, "daemon_ping", Value(nullptr),
                            std::chrono::milliseconds(600));
          NativeValue st = daemon_status_locked();
          emit("daemon_status", st);
          return st;
        } catch (...) {
          // Child alive but socket not answering; fall through to bounded readiness loop.
        }
      } else {
        reap_exited_child_locked(status);
      }
    }

    if (managed_pid_ <= 0) {
      start_managed_child_locked();
    }

    const auto deadline = Clock::now() + kDaemonStartupTimeout;
    std::string last_error;
    while (Clock::now() < deadline) {
      {
        std::lock_guard g(mu_);
        if (shutting_down_) {
          stop_managed_child_locked();
          throw std::runtime_error("host/pike shut down during daemon startup");
        }
      }
      int status = 0;
      pid_t r = ::waitpid(managed_pid_, &status, WNOHANG);
      if (r == managed_pid_) {
        reap_exited_child_locked(status);
        throw std::runtime_error("Pike daemon exited during startup (check pike binary & args)");
      }
      try {
        Value ping = control_rpc(socket_path_, "daemon_ping", Value(nullptr),
                                 std::chrono::milliseconds(400));
        const Value* data = ping.find("data");
        const Value* ver = data ? data->find("protocol_version") : nullptr;
        if (ver && ver->as_int(1) != 1) {
          stop_managed_child_locked();
          throw std::runtime_error("Unsupported Pike host protocol_version " +
                                   std::to_string(ver->as_int(0)));
        }
        ::chmod(socket_path_.c_str(), 0600);
        NativeValue st = daemon_status_locked();
        emit("daemon_status", st);
        return st;
      } catch (const std::exception& e) {
        last_error = e.what();
        if (last_error.find("Unsupported Pike host protocol_version") != std::string::npos) {
          throw;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    stop_managed_child_locked();
    throw std::runtime_error("Timed out waiting for Pike daemon readiness" +
                             (last_error.empty() ? "" : ": " + last_error));
  }

  void start_managed_child_locked() {
    socket_path_ = default_daemon_socket_path();
    external_mode_ = false;
    external_running_ = false;

    fs::path dir = fs::path(socket_path_).parent_path();
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
      throw std::runtime_error("Failed to create daemon socket directory '" + dir.string() +
                               "': " + ec.message());
    }
    if (::chmod(dir.c_str(), 0700) != 0) {
      throw std::runtime_error("Failed to chmod daemon socket directory '" + dir.string() +
                               "': " + std::strerror(errno));
    }
    ::unlink(socket_path_.c_str());

    int stdin_pipe[2]{-1, -1};
    if (::pipe2(stdin_pipe, O_CLOEXEC) != 0) {
      throw std::runtime_error(std::string("pipe2 failed: ") + std::strerror(errno));
    }
    Fd child_stdin_rd(stdin_pipe[0]);
    Fd parent_stdin_wr(stdin_pipe[1]);

    const std::string parent_pid = std::to_string(static_cast<long long>(::getpid()));
    std::vector<std::string> args = {
        resolved_bin_, "daemon", "start", "--socket", socket_path_,
        "--parent-death-exit", "--parent-pid", parent_pid,
        "--parent-eof-stdin", "--max-sessions", std::to_string(kMaxSessions),
        "--idle-ttl", kIdleTtl};
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);

    pid_t pid = ::fork();
    if (pid < 0) {
      throw std::runtime_error(std::string("fork failed: ") + std::strerror(errno));
    }
    if (pid == 0) {
      ::dup2(child_stdin_rd.get(), STDIN_FILENO);
      int devnull = ::open("/dev/null", O_RDWR);
      if (devnull >= 0) {
        ::dup2(devnull, STDOUT_FILENO);
        ::dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) ::close(devnull);
      }
      child_stdin_rd.reset();
      parent_stdin_wr.reset();
      if (resolved_bin_.find('/') != std::string::npos) {
        ::execv(resolved_bin_.c_str(), argv.data());
      } else {
        ::execvp(resolved_bin_.c_str(), argv.data());
      }
      _exit(127);
    }

    child_stdin_rd.reset();
    managed_pid_ = pid;
    managed_stdin_fd_ = parent_stdin_wr.release();
  }

  void reap_exited_child_locked(int status) {
    const bool had_pid = managed_pid_ > 0;
    if (managed_stdin_fd_ >= 0) {
      ::close(managed_stdin_fd_);
      managed_stdin_fd_ = -1;
    }
    managed_pid_ = -1;
    if (!socket_path_.empty() && !external_mode_) {
      ::unlink(socket_path_.c_str());
    }
    if (had_pid) {
      NativeValue::Object ev;
      ev["code"] = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
      if (WIFSIGNALED(status)) ev["signal"] = WTERMSIG(status);
      emit("daemon_exited", NativeValue(std::move(ev)));
    }
  }

  void stop_managed_child_locked() {
    if (managed_stdin_fd_ >= 0) {
      ::close(managed_stdin_fd_);
      managed_stdin_fd_ = -1;
    }
    if (managed_pid_ > 0) {
      const pid_t pid = managed_pid_;
      int status = 0;
      auto wait_until = [&](Clock::time_point deadline) -> bool {
        while (Clock::now() < deadline) {
          pid_t r = ::waitpid(pid, &status, WNOHANG);
          if (r == pid || (r < 0 && errno != EINTR)) return true;
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
      };
      bool exited = wait_until(Clock::now() + kShutdownGrace);
      if (!exited) {
        ::kill(pid, SIGTERM);
        exited = wait_until(Clock::now() + kTermGrace);
      }
      if (!exited) {
        ::kill(pid, SIGKILL);
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
      }
      reap_exited_child_locked(status);
    } else if (!socket_path_.empty() && !external_mode_) {
      ::unlink(socket_path_.c_str());
    }
  }

  NativeValue daemon_status(const HostOptions& overrides) {
    std::lock_guard lock(daemon_mu_);
    if (!overrides.daemon_socket.empty()) {
      HostOptions eff = merge_options(options_, overrides);
      return make_daemon_status(eff);
    }
    if (managed_pid_ > 0) {
      int status = 0;
      if (::waitpid(managed_pid_, &status, WNOHANG) == managed_pid_) {
        reap_exited_child_locked(status);
      }
    }
    if (!socket_path_.empty()) return daemon_status_locked();
    return make_daemon_status(options_);
  }

  std::string probe(const ProbeOptions& opts) {
    HostOptions over;
    over.pike_bin = opts.pike_bin;
    over.daemon_socket = opts.daemon_socket;
    over.external_daemon = opts.external_daemon;
    try {
      (void)ensure_daemon(over);
      std::string sock;
      {
        std::lock_guard lock(daemon_mu_);
        sock = socket_path_;
      }
      Value params = Value::object();
      if (opts.refresh) params["refresh"] = Value(true);
      if (opts.offline) params["offline"] = Value(true);
      if (!opts.cwd.empty()) params["cwd"] = Value(opts.cwd);
      if (opts.has_project_trust_override) {
        params["project_trust_override"] = Value(opts.project_trust_override);
      }
      Value resp = control_rpc(sock, "daemon_probe", params, kControlRpcTimeout, "cppsh-probe");
      return extract_probe_data(resp).dump();
    } catch (const std::exception& daemon_err) {
      if (opts.external_daemon || !opts.daemon_socket.empty()) throw;
      HostOptions base;
      {
        std::lock_guard lock(mu_);
        if (shutting_down_) throw;
      }
      std::lock_guard lock(daemon_mu_);
      if (!options_.daemon_socket.empty()) throw daemon_err;
      const std::string bin = resolve_pike_binary(options_, opts.pike_bin);
      try {
        return run_probe_subprocess(bin, opts);
      } catch (const std::exception& cli_err) {
        throw std::runtime_error(std::string(daemon_err.what()) + "; CLI fallback failed: " +
                                 cli_err.what());
      }
    }
  }

  std::string list_workspace_sessions(const std::string& cwd, const HostOptions& overrides) {
    const std::string eff_cwd = normalize_cwd(cwd);
    std::map<std::string, SessionSummaryRow> by_id;

    try {
      (void)ensure_daemon(overrides);
      std::string sock;
      {
        std::lock_guard lock(daemon_mu_);
        sock = socket_path_;
      }
      Value resp = control_rpc(sock, "daemon_list_sessions", Value(nullptr),
                               std::chrono::milliseconds(3000), "cppsh-list");
      if (const Value* data = resp.find("data"); data && data->is_object()) {
        if (const Value* arr = data->find("sessions"); arr && arr->is_array()) {
          for (const auto& item : arr->arr) {
            if (!item.is_object()) continue;
            const auto* c = item.find("cwd");
            if (!c || !paths_equal(c->as_string(), eff_cwd)) continue;
            SessionSummaryRow row;
            if (const auto* sid = item.find("session_id"); sid) {
              row.session_id = std::string(sid->as_string());
            }
            if (const auto* k = item.find("key"); k) row.key = std::string(k->as_string());
            if (const auto* loc = item.find("session_locator"); loc) {
              row.path = std::string(loc->as_string());
            }
            row.cwd = std::string(c->as_string());
            if (const auto* mc = item.find("message_count"); mc) {
              row.message_count = mc->as_int();
              row.record_count = row.message_count;
            }
            if (const auto* st = item.find("is_streaming"); st) {
              row.is_streaming = st->as_bool();
            }
            if (const auto* at = item.find("attached"); at) row.attached = at->as_bool();
            row.hosted = true;
            if (!row.session_id.empty()) by_id[row.session_id] = std::move(row);
          }
        }
      }
    } catch (...) {
      // Disk discovery below still works without a running daemon.
    }

    fs::path session_dir;
    if (std::string override_dir = non_empty_env("PIKE_SESSION_DIR"); !override_dir.empty()) {
      session_dir = fs::path(override_dir);
    } else {
      fs::path data_dir = resolve_pike_data_dir();
      if (!data_dir.empty()) {
        session_dir = data_dir / "sessions" / encode_session_dir_name(eff_cwd);
      }
    }

    std::error_code ec;
    if (!session_dir.empty() && fs::is_directory(session_dir, ec)) {
      std::vector<fs::path> files;
      for (fs::directory_iterator it(session_dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code sec;
        if (it->is_regular_file(sec) && !sec && it->path().extension() == ".jsonl") {
          files.push_back(it->path());
        }
      }
      std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        std::error_code e1, e2;
        auto ta = fs::last_write_time(a, e1);
        auto tb = fs::last_write_time(b, e2);
        if (e1 || e2) return a.filename().string() > b.filename().string();
        return ta > tb;
      });
      for (const auto& file : files) {
        auto row = read_session_summary(file, eff_cwd);
        if (!row) continue;
        auto it = by_id.find(row->session_id);
        if (it != by_id.end()) {
          it->second.name = std::move(row->name);
          it->second.first_message = std::move(row->first_message);
          it->second.title = std::move(row->title);
          it->second.created_ms = row->created_ms;
          it->second.updated_ms = row->updated_ms;
          it->second.record_count = row->record_count;
          it->second.message_count = row->message_count;
          if (it->second.path.empty()) it->second.path = row->path;
          it->second.cwd = row->cwd;
        } else {
          if (row->key.empty()) row->key = "ade-resume-" + row->session_id;
          by_id.emplace(row->session_id, std::move(*row));
        }
      }
    }

    std::vector<SessionSummaryRow> rows;
    rows.reserve(by_id.size());
    for (auto& [_, r] : by_id) rows.push_back(std::move(r));
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
      if (a.updated_ms != b.updated_ms) return a.updated_ms > b.updated_ms;
      return a.session_id < b.session_id;
    });

    Value out = Value::array();
    for (const auto& r : rows) {
      Value obj = Value::object();
      obj["session_id"] = Value(r.session_id);
      obj["key"] = Value(r.key);
      obj["path"] = Value(r.path);
      obj["session_locator"] = Value(r.path);
      obj["cwd"] = Value(r.cwd);
      obj["title"] = Value(r.title);
      obj["name"] = Value(r.name);
      obj["first_message"] = Value(r.first_message);
      obj["created_ms"] = Value(r.created_ms);
      obj["updated_ms"] = Value(r.updated_ms);
      obj["record_count"] = Value(r.record_count);
      obj["message_count"] = Value(r.message_count);
      obj["is_streaming"] = Value(r.is_streaming);
      obj["attached"] = Value(r.attached);
      obj["hosted"] = Value(r.hosted);
      out.push(std::move(obj));
    }
    return out.dump();
  }

  void ensure_io_thread_locked() {
    if (io_running_) return;
    if (::pipe2(wake_pipe_, O_NONBLOCK | O_CLOEXEC) != 0) {
      throw std::runtime_error(std::string("pipe2(wake) failed: ") + std::strerror(errno));
    }
    io_running_ = true;
    try {
      io_thread_ = std::thread([this]() { io_loop(); });
    } catch (...) {
      ::close(wake_pipe_[0]);
      ::close(wake_pipe_[1]);
      wake_pipe_[0] = -1;
      wake_pipe_[1] = -1;
      io_running_ = false;
      throw;
    }
  }

  void wake_io() {
    int fd;
    {
      std::lock_guard lock(mu_);
      fd = wake_pipe_[1];
    }
    if (fd >= 0) {
      char b = 1;
      ssize_t rc = ::write(fd, &b, 1);
      (void)rc;
    }
  }

  int connect(const HostOptions& overrides) {
    (void)ensure_daemon(overrides);
    std::string sock;
    {
      std::lock_guard lock(daemon_mu_);
      sock = socket_path_;
    }
    Fd fd = connect_unix_socket(sock, kConnectTimeout);
    int id = 0;
    {
      std::lock_guard lock(mu_);
      if (shutting_down_) throw std::runtime_error("host/pike has been shut down");
      ensure_io_thread_locked();
      id = next_conn_id_++;
      auto conn = std::make_shared<Connection>();
      conn->fd = std::move(fd);
      conn->id = id;
      connections_.emplace(id, std::move(conn));
    }
    wake_io();
    return id;
  }

  void send_line(int conn_id, const std::string& ndjson_line) {
    std::string line = trim_crlf(ndjson_line);
    line.push_back('\n');
    Fd dup_fd;
    {
      std::lock_guard lock(mu_);
      if (shutting_down_) throw std::runtime_error("host/pike has been shut down");
      auto it = connections_.find(conn_id);
      if (it == connections_.end() || it->second->closed.load()) {
        throw std::runtime_error("Unknown or closed host/pike connection " +
                                 std::to_string(conn_id));
      }
      dup_fd.reset(::dup(it->second->fd.get()));
      if (!dup_fd) {
        throw std::runtime_error(std::string("dup failed: ") + std::strerror(errno));
      }
    }
    write_all_fd(dup_fd.get(), line, Clock::now() + kConnectTimeout);
  }

  void close_connection(const std::shared_ptr<Connection>& conn,
                        const std::optional<std::string>& error) {
    Fd fd;
    {
      std::lock_guard lock(mu_);
      if (conn->closed.exchange(true)) return;
      auto it = connections_.find(conn->id);
      if (it != connections_.end() && it->second == conn) {
        connections_.erase(it);
      }
      fd = std::move(conn->fd);
    }
    if (fd) {
      ::shutdown(fd.get(), SHUT_RDWR);
      fd.reset();
    }
    NativeValue::Object ev;
    ev["connId"] = conn->id;
    if (error && !error->empty()) ev["error"] = *error;
    emit("closed", NativeValue(std::move(ev)));
  }

  void close(int conn_id) {
    std::shared_ptr<Connection> conn;
    {
      std::lock_guard lock(mu_);
      auto it = connections_.find(conn_id);
      if (it == connections_.end()) return;
      conn = it->second;
    }
    close_connection(conn, std::nullopt);
  }

  // Runs without holding mu_; emits lines as they arrive and returns true when closed.
  bool drain_conn_read(const std::shared_ptr<Connection>& conn) {
    char buf[65536];
    for (;;) {
      if (conn->closed.load()) return true;
      ssize_t n = ::recv(conn->fd.get(), buf, sizeof(buf), 0);
      if (n > 0) {
        if (conn->read_buf.size() + static_cast<size_t>(n) > kMaxNdjsonLineBytes) {
          close_connection(conn, std::string("NDJSON frame exceeds 64 MiB limit"));
          return true;
        }
        conn->read_buf.append(buf, static_cast<size_t>(n));
        size_t start = 0;
        std::vector<std::string> lines;
        for (;;) {
          size_t nl = conn->read_buf.find('\n', start);
          if (nl == std::string::npos) break;
          std::string line = conn->read_buf.substr(start, nl - start);
          if (!line.empty() && line.back() == '\r') line.pop_back();
          if (!line.empty()) lines.push_back(std::move(line));
          start = nl + 1;
        }
        if (start > 0) conn->read_buf.erase(0, start);
        for (const auto& line : lines) {
          if (conn->closed.load()) return true;
          NativeValue::Object ev;
          ev["connId"] = conn->id;
          ev["line"] = line;
          emit("line", NativeValue(std::move(ev)));
        }
        continue;
      }
      if (n == 0) {
        std::string tail = trim_crlf(std::move(conn->read_buf));
        conn->read_buf.clear();
        if (!tail.empty() && !conn->closed.load()) {
          NativeValue::Object ev;
          ev["connId"] = conn->id;
          ev["line"] = std::move(tail);
          emit("line", NativeValue(std::move(ev)));
        }
        close_connection(conn, std::nullopt);
        return true;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
      close_connection(conn, std::string("Pike socket read error: ") + std::strerror(errno));
      return true;
    }
  }

  void io_loop() {
    for (;;) {
      std::vector<pollfd> fds;
      std::vector<std::shared_ptr<Connection>> conns;
      {
        std::lock_guard lock(mu_);
        if (shutting_down_) break;
        fds.push_back(pollfd{wake_pipe_[0], POLLIN, 0});
        conns.push_back(nullptr);
        for (const auto& [id, conn] : connections_) {
          if (conn->closed.load()) continue;
          fds.push_back(pollfd{conn->fd.get(), POLLIN, 0});
          conns.push_back(conn);
        }
      }

      int pr = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 500);
      if (pr < 0) {
        if (errno == EINTR) continue;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        continue;
      }
      if (fds[0].revents & POLLIN) {
        char drain[256];
        while (::read(wake_pipe_[0], drain, sizeof(drain)) > 0) {
        }
      }
      if (pr <= 0) continue;

      for (size_t i = 1; i < fds.size(); ++i) {
        short rev = fds[i].revents;
        if (!(rev & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) continue;
        const auto& conn = conns[i];
        if (!conn || conn->closed.load()) continue;
        if (rev & POLLNVAL) {
          close_connection(conn, std::string("invalid socket descriptor"));
          continue;
        }
        (void)drain_conn_read(conn);
      }
    }
  }

  void enqueue(std::function<void()> task) { pool_->enqueue(std::move(task)); }

  void shutdown() {
    {
      std::lock_guard lock(daemon_mu_);
      std::lock_guard g(mu_);
      if (shutting_down_) return;
      shutting_down_ = true;
    }

    pool_->shutdown();

    wake_io();
    if (io_thread_.joinable()) io_thread_.join();
    {
      std::lock_guard lock(mu_);
      if (wake_pipe_[0] >= 0) {
        ::close(wake_pipe_[0]);
        wake_pipe_[0] = -1;
      }
      if (wake_pipe_[1] >= 0) {
        ::close(wake_pipe_[1]);
        wake_pipe_[1] = -1;
      }
    }

    std::vector<std::shared_ptr<Connection>> remaining;
    {
      std::lock_guard lock(mu_);
      for (auto& [id, conn] : connections_) {
        if (conn->fd) ::shutdown(conn->fd.get(), SHUT_RDWR);
        remaining.push_back(conn);
      }
      connections_.clear();
    }
    for (const auto& conn : remaining) {
      close_connection(conn, std::nullopt);
    }

    std::lock_guard lock(daemon_mu_);
    stop_managed_child_locked();
    external_running_ = false;
    emit_status();
  }

  HostOptions options_;
  mutable std::mutex mu_;
  HostEventSink event_sink_;
  cppsh::Engine* engine_ = nullptr;
  bool shutting_down_ = false;

  // Lock order: daemon_mu_ may be acquired before mu_, never the reverse.
  std::mutex daemon_mu_;
  pid_t managed_pid_ = -1;
  int managed_stdin_fd_ = -1;
  bool external_mode_ = false;
  bool external_running_ = false;
  std::string socket_path_;
  std::string resolved_bin_ = "pike";

  std::map<int, std::shared_ptr<Connection>> connections_;
  int next_conn_id_ = 1;
  std::thread io_thread_;
  bool io_running_ = false;
  int wake_pipe_[2]{-1, -1};

  std::shared_ptr<HostWorkerPool> pool_;
};

PikeHost::PikeHost(HostOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
PikeHost::~PikeHost() = default;

void PikeHost::set_event_sink(HostEventSink sink) { impl_->set_event_sink(std::move(sink)); }
void PikeHost::set_engine(cppsh::Engine* engine) { impl_->set_engine(engine); }
void PikeHost::shutdown() { impl_->shutdown(); }
void PikeHost::enqueue(std::function<void()> task) { impl_->enqueue(std::move(task)); }
std::shared_ptr<HostWorkerPool> PikeHost::worker_pool() const { return impl_->pool_; }
HostOptions PikeHost::host_options() const {
  std::lock_guard lock(impl_->mu_);
  HostOptions out = impl_->options_;
  out.worker_pool = impl_->pool_;
  if (impl_->event_sink_) {
    out.event_sink = std::make_shared<HostEventSink>(impl_->event_sink_);
  }
  return out;
}

NativeValue PikeHost::ensure_daemon(const HostOptions& overrides) {
  return impl_->ensure_daemon(overrides);
}
NativeValue PikeHost::daemon_status(const HostOptions& overrides) const {
  return impl_->daemon_status(overrides);
}
std::string PikeHost::probe(const ProbeOptions& opts) { return impl_->probe(opts); }
std::string PikeHost::list_workspace_sessions(const std::string& cwd,
                                              const HostOptions& overrides) {
  return impl_->list_workspace_sessions(cwd, overrides);
}
int PikeHost::connect(const HostOptions& overrides) { return impl_->connect(overrides); }
void PikeHost::send_line(int conn_id, const std::string& ndjson_line) {
  impl_->send_line(conn_id, ndjson_line);
}
void PikeHost::close(int conn_id) { impl_->close(conn_id); }

namespace {

void register_pike_fns(NativeRegistry::ModuleBuilder& mod, std::shared_ptr<PikeHost> host) {
  mod.async_fn("ensureDaemon",
               [host](std::span<const NativeValue> args, NativeAsyncCallback done) {
                 HostOptions over = options_from_args({}, args);
                 host->enqueue([host, over, done = std::move(done)]() mutable {
                   try {
                     done(NativeAsyncResult::resolve(host->ensure_daemon(over)));
                   } catch (const std::exception& e) {
                     done(NativeAsyncResult::reject(e.what()));
                   }
                 });
               })
      .async_fn("probe",
                [host](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  ProbeOptions over = probe_options_from_args(args);
                  host->enqueue([host, over, done = std::move(done)]() mutable {
                    try {
                      done(NativeAsyncResult::resolve(NativeValue(host->probe(over))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("listWorkspaceSessions",
                [host](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  std::string cwd =
                      (args.empty() || !args[0].is_string()) ? "" : args[0].as_string();
                  HostOptions over;
                  if (args.size() > 1 && args[1].is_object()) {
                    over = options_from_args({}, args.subspan(1, 1));
                  }
                  host->enqueue([host, cwd = std::move(cwd), over, done = std::move(done)]() mutable {
                    try {
                      done(NativeAsyncResult::resolve(
                          NativeValue(host->list_workspace_sessions(cwd, over))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("connect",
                [host](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  HostOptions over = options_from_args({}, args);
                  host->enqueue([host, over, done = std::move(done)]() mutable {
                    try {
                      int conn_id = host->connect(over);
                      NativeValue::Object out;
                      out["connId"] = conn_id;
                      done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("sendLine",
                [host](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  if (args.size() < 2 || !args[0].is_number() || !args[1].is_string()) {
                    done(NativeAsyncResult::reject(
                        "sendLine expects (connId: number, line: string)"));
                    return;
                  }
                  int conn_id = static_cast<int>(args[0].as_number());
                  std::string line = args[1].as_string();
                  host->enqueue([host, conn_id, line = std::move(line), done = std::move(done)]() mutable {
                    try {
                      host->send_line(conn_id, line);
                      done(NativeAsyncResult::resolve(NativeValue(nullptr)));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("close",
                [host](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  if (args.empty() || !args[0].is_number()) {
                    done(NativeAsyncResult::reject("close expects (connId: number)"));
                    return;
                  }
                  int conn_id = static_cast<int>(args[0].as_number());
                  host->enqueue([host, conn_id, done = std::move(done)]() mutable {
                    try {
                      host->close(conn_id);
                      done(NativeAsyncResult::resolve(NativeValue(nullptr)));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("daemonStatus",
                [host](std::span<const NativeValue>, NativeAsyncCallback done) {
                  host->enqueue([host, done = std::move(done)]() mutable {
                    try {
                      done(NativeAsyncResult::resolve(host->daemon_status()));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                });
}

}  // namespace

void register_host_pike(NativeRegistry& registry, HostOptions options) {
  auto host = std::make_shared<PikeHost>(std::move(options));
  auto mod = registry.module("host/pike");
  register_pike_fns(mod, std::move(host));
}

void register_host_pike(NativeRegistry& registry, std::shared_ptr<PikeHost> host) {
  auto mod = registry.module("host/pike");
  register_pike_fns(mod, std::move(host));
}

}  // namespace cppsh::ade
