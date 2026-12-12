#include "ade_host.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"
#include "proc_runner.hpp"

#include <doctest/doctest.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cppsh;

namespace {

namespace fs = std::filesystem;

class ScopedEnv {
 public:
  ScopedEnv(const char* key, const std::string& value) : key_(key) {
    if (const char* old = std::getenv(key)) {
      had_old_ = true;
      old_ = old;
    }
    ::setenv(key, value.c_str(), 1);
  }
  ~ScopedEnv() {
    if (had_old_) {
      ::setenv(key_.c_str(), old_.c_str(), 1);
    } else {
      ::unsetenv(key_.c_str());
    }
  }

 private:
  std::string key_;
  std::string old_;
  bool had_old_ = false;
};

std::string find_pike_binary() {
  if (const char* env = std::getenv("PIKE_TEST_BIN"); env && *env != '\0') {
    if (::access(env, X_OK) == 0) return env;
  }
  const std::string local =
      "/home/lansy/Work/github/coding-agent/pike/build/release/pike";
  if (::access(local.c_str(), X_OK) == 0) return local;
  ade::HostOptions empty;
  const std::string resolved = ade::resolve_pike_binary(empty);
  if (resolved != "pike" && ::access(resolved.c_str(), X_OK) == 0) return resolved;
  return {};
}

struct TempTree {
  fs::path root;
  TempTree() {
    root = fs::temp_directory_path() /
           ("cppsh_pike_host_test_" + std::to_string(::getpid()) + "_" +
            std::to_string(counter++));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
  }
  ~TempTree() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  static inline int counter = 0;
};

std::string json_str(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') out.push_back('\\');
    if (c == '\n') {
      out += "\\n";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('"');
  return out;
}

struct CapturedEvents {
  std::mutex mu;
  std::condition_variable cv;
  std::vector<std::pair<std::string, NativeValue>> events;

  ade::HostEventSink sink() {
    return [this](std::string_view ev, NativeValue payload) {
      {
        std::lock_guard lock(mu);
        events.emplace_back(std::string(ev), std::move(payload));
      }
      cv.notify_all();
    };
  }

  bool wait_for_line(int conn_id,
                     std::string_view needle,
                     std::chrono::milliseconds timeout = std::chrono::seconds(8)) {
    std::unique_lock lock(mu);
    return cv.wait_for(lock, timeout, [&]() {
      for (const auto& [ev, payload] : events) {
        if (ev != "line" || !payload.is_object()) continue;
        const auto& obj = payload.as_object();
        auto cid = obj.find("connId");
        auto line = obj.find("line");
        if (cid != obj.end() && line != obj.end() &&
            static_cast<int>(cid->second.as_number()) == conn_id &&
            line->second.as_string().find(needle) != std::string::npos) {
          return true;
        }
      }
      return false;
    });
  }

  std::vector<std::string> lines_for(int conn_id) {
    std::lock_guard lock(mu);
    std::vector<std::string> out;
    for (const auto& [ev, payload] : events) {
      if (ev != "line" || !payload.is_object()) continue;
      const auto& obj = payload.as_object();
      auto cid = obj.find("connId");
      auto line = obj.find("line");
      if (cid != obj.end() && line != obj.end() &&
          static_cast<int>(cid->second.as_number()) == conn_id) {
        out.push_back(line->second.as_string());
      }
    }
    return out;
  }

  bool has_event(std::string_view ev, std::string_view needle = {}) {
    std::lock_guard lock(mu);
    for (const auto& [name, payload] : events) {
      if (name == ev && payload.as_string().find(needle) != std::string::npos) return true;
      if (name == ev && needle.empty()) return true;
      if (name == ev && payload.is_object()) {
        for (const auto& [_, v] : payload.as_object()) {
          if (v.is_string() && v.as_string().find(needle) != std::string::npos) return true;
          if (v.is_number() && std::to_string(static_cast<int>(v.as_number())) == needle) {
            return true;
          }
        }
      }
    }
    return false;
  }
};

}  // namespace

TEST_CASE("host/pike binary discovery order: CLI -> PIKE_BIN -> pikeBin -> PATH") {
  TempTree tmp;
  const fs::path bin_dir = tmp.root / "bin";
  fs::create_directories(bin_dir);
  auto make_exe = [&](const std::string& name) {
    fs::path p = bin_dir / name;
    std::ofstream(p) << "#!/bin/sh\nexit 0\n";
    fs::permissions(p, fs::perms::owner_all);
  };
  make_exe("pike");
  make_exe("pike-user");
  make_exe("pike-env");
  make_exe("pike-cli");

  ScopedEnv path_env("PATH", bin_dir.string());
  ScopedEnv pike_env("PIKE_BIN", "");

  ade::HostOptions opts;
  CHECK(ade::resolve_pike_binary(opts, (bin_dir / "pike-user").string()) ==
        (bin_dir / "pike-user").string());
  CHECK(ade::resolve_pike_binary(opts) == (bin_dir / "pike").string());

  ::setenv("PIKE_BIN", (bin_dir / "pike-env").c_str(), 1);
  CHECK(ade::resolve_pike_binary(opts, (bin_dir / "pike-user").string()) ==
        (bin_dir / "pike-env").string());

  opts.pike_bin = (bin_dir / "pike-cli").string();
  CHECK(ade::resolve_pike_binary(opts, (bin_dir / "pike-user").string()) ==
        (bin_dir / "pike-cli").string());
}

TEST_CASE("host/pike managed daemon + AF_UNIX NDJSON + probe + session discovery (real pike mock)") {
  const std::string pike_bin = find_pike_binary();
  if (pike_bin.empty()) {
    MESSAGE("Skipping host/pike integration test: pike binary not found");
    return;
  }

  TempTree tmp;
  const fs::path ws = tmp.root / "ws";
  fs::create_directories(ws);
  ScopedEnv runtime_env("XDG_RUNTIME_DIR", (tmp.root / "run").string());
  ScopedEnv data_env("PIKE_DATA_DIR", (tmp.root / "data").string());
  ScopedEnv config_env("PIKE_CONFIG_DIR", (tmp.root / "config").string());
  ScopedEnv state_env("PIKE_STATE_DIR", (tmp.root / "state").string());
  ScopedEnv provider_env("PIKE_PROVIDER", "mock");
  ScopedEnv ext_sock_env("PIKE_DAEMON_SOCKET", "");

  ade::HostOptions opts;
  opts.pike_bin = pike_bin;
  auto captured = std::make_shared<CapturedEvents>();
  opts.event_sink = std::make_shared<ade::HostEventSink>(captured->sink());

  pid_t daemon_pid = -1;
  std::string socket_path;
  {
    ade::PikeHost host(opts);
    const auto st = host.ensure_daemon().as_object();
    CHECK(st.at("running").as_bool() == true);
    CHECK(st.at("managed").as_bool() == true);
    CHECK(st.at("pikeBin").as_string() == pike_bin);
    daemon_pid = static_cast<pid_t>(st.at("pid").as_number());
    socket_path = st.at("socketPath").as_string();
    REQUIRE(daemon_pid > 0);

    struct stat sock_st{};
    REQUIRE(::stat(socket_path.c_str(), &sock_st) == 0);
    CHECK((sock_st.st_mode & 0777) == 0600);
    struct stat dir_st{};
    REQUIRE(::stat(fs::path(socket_path).parent_path().c_str(), &dir_st) == 0);
    CHECK((dir_st.st_mode & 0777) == 0700);

    // Idempotent ensureDaemon reuses the live managed child.
    const auto st2 = host.ensure_daemon().as_object();
    CHECK(static_cast<pid_t>(st2.at("pid").as_number()) == daemon_pid);

    // Probe over daemon_probe UDS.
    ade::ProbeOptions probe_opts;
    probe_opts.offline = true;
    probe_opts.cwd = ws.string();
    const std::string probe_json = host.probe(probe_opts);
    CHECK(probe_json.find("\"protocol_version\":1") != std::string::npos);
    CHECK(probe_json.find("mock/mock") != std::string::npos);

    // Connection 1: attach + streaming prompt.
    const int conn1 = host.connect();
    CHECK(conn1 >= 1);
    const std::string attach1 =
        "{\"type\":\"request\",\"id\":\"a1\",\"command\":\"daemon_attach\",\"params\":{"
        "\"key\":\"test-session-1\",\"protocol_version\":1,"
        "\"history_projection\":\"active_window\",\"session_spec\":{\"cwd\":" +
        json_str(ws.string()) + ",\"allow_interactions\":true}}}";
    host.send_line(conn1, attach1);
    REQUIRE(captured->wait_for_line(conn1, "\"event\":\"snapshot\""));

    // Submit a >128 KiB prompt to exercise large-frame & partial-read NDJSON reassembly.
    const std::string big_text(150 * 1024, 'x');
    host.send_line(conn1,
                   "{\"type\":\"request\",\"id\":\"p1\",\"command\":\"submit_prompt\","
                   "\"params\":{\"prompt\":" +
                       json_str("Hello mock " + big_text) + ",\"reject_if_busy\":true}}");
    REQUIRE(captured->wait_for_line(conn1, "\"kind\":\"run_finished\""));

    const auto lines1 = captured->lines_for(conn1);
    std::string session_id_1;
    const std::string sid_key = "\"session_id\":\"";
    for (const auto& line : lines1) {
      if (line.find("\"command\":\"daemon_attach\"") != std::string::npos) {
        auto p = line.find(sid_key);
        if (p != std::string::npos) {
          p += sid_key.size();
          auto end = line.find('"', p);
          session_id_1 = line.substr(p, end - p);
        }
        break;
      }
    }
    REQUIRE_FALSE(session_id_1.empty());
    bool saw_text_delta = false;
    bool saw_run_finished = false;
    int last_rev = 0;  // initial snapshot is revision 0; patches start at 1
    bool monotonic = true;
    for (const auto& line : lines1) {
      if (line.find("\"kind\":\"assistant_text_delta\"") != std::string::npos &&
          line.find("Hello from the pike mock adapter.") != std::string::npos) {
        saw_text_delta = true;
      }
      if (line.find("\"kind\":\"run_finished\"") != std::string::npos &&
          line.find("\"outcome\":\"completed\"") != std::string::npos) {
        saw_run_finished = true;
      }
      const std::string rev_key = "\"revision\":";
      auto pos = line.find(rev_key);
      if (pos != std::string::npos && line.find("\"event\":\"patch\"") != std::string::npos) {
        int rev = std::atoi(line.c_str() + pos + rev_key.size());
        if (rev != last_rev + 1) monotonic = false;
        last_rev = rev;
      }
    }
    CHECK(saw_text_delta);
    CHECK(saw_run_finished);
    CHECK(monotonic);
    CHECK(last_rev >= 5);

    // Connection 2: concurrent second attach stream on the same daemon.
    const int conn2 = host.connect();
    CHECK(conn2 != conn1);
    host.send_line(conn2,
                   "{\"type\":\"request\",\"id\":\"a2\",\"command\":\"daemon_attach\","
                   "\"params\":{\"key\":\"test-session-2\",\"protocol_version\":1,"
                   "\"history_projection\":\"metadata_only\",\"session_spec\":{\"cwd\":" +
                       json_str(ws.string()) + "}}}");
    REQUIRE(captured->wait_for_line(conn2, "\"event\":\"snapshot\""));
    host.send_line(conn2,
                   "{\"type\":\"request\",\"id\":\"p2\",\"command\":\"submit_prompt\","
                   "\"params\":{\"prompt\":\"second session\"}}");
    REQUIRE(captured->wait_for_line(conn2, "\"kind\":\"run_finished\""));

    // Session discovery sees both persisted JSONL v4 sessions for ws.
    const std::string sessions_json = host.list_workspace_sessions(ws.string());
    CHECK(sessions_json.find(session_id_1) != std::string::npos);
    CHECK(sessions_json.find("\"hosted\":true") != std::string::npos);

    host.close(conn2);
    host.shutdown();

    CHECK(captured->has_event("closed", std::to_string(conn2)));
    CHECK(captured->has_event("daemon_exited"));
    // Zero zombies: child must already be reaped.
    int status = 0;
    errno = 0;
    CHECK(::waitpid(daemon_pid, &status, WNOHANG) == -1);
    CHECK(errno == ECHILD);
    CHECK_FALSE(fs::exists(socket_path));
  }
}

TEST_CASE("host/pike external daemon socket attaches without owning daemon lifetime") {
  const std::string pike_bin = find_pike_binary();
  if (pike_bin.empty()) {
    MESSAGE("Skipping host/pike external socket test: pike binary not found");
    return;
  }

  TempTree tmp;
  ScopedEnv runtime_env("XDG_RUNTIME_DIR", (tmp.root / "run").string());
  ScopedEnv data_env("PIKE_DATA_DIR", (tmp.root / "data").string());
  ScopedEnv config_env("PIKE_CONFIG_DIR", (tmp.root / "config").string());
  ScopedEnv state_env("PIKE_STATE_DIR", (tmp.root / "state").string());
  ScopedEnv provider_env("PIKE_PROVIDER", "mock");
  ScopedEnv ext_sock_env("PIKE_DAEMON_SOCKET", "");

  ade::HostOptions managed_opts;
  managed_opts.pike_bin = pike_bin;
  ade::PikeHost managed(managed_opts);
  const auto mst = managed.ensure_daemon().as_object();
  const auto daemon_pid = static_cast<pid_t>(mst.at("pid").as_number());
  const std::string sock = mst.at("socketPath").as_string();

  {
    ade::HostOptions ext_opts;
    ext_opts.pike_bin = pike_bin;
    ext_opts.daemon_socket = sock;
    ext_opts.external_daemon = true;
    ade::PikeHost external(ext_opts);
    const auto est = external.ensure_daemon().as_object();
    CHECK(est.at("running").as_bool() == true);
    CHECK(est.at("managed").as_bool() == false);
    CHECK(est.at("socketPath").as_string() == sock);
    const int c = external.connect();
    external.send_line(c, "{\"type\":\"request\",\"id\":\"ping-1\",\"command\":\"daemon_ping\"}");
    external.shutdown();
  }

  // External host teardown must NOT kill the shared daemon.
  int status = 0;
  CHECK(::waitpid(daemon_pid, &status, WNOHANG) == 0);
  managed.shutdown();
  CHECK(::waitpid(daemon_pid, &status, WNOHANG) == -1);
}

TEST_CASE("host/pike JS bridge over dual-thread Engine streams real Pike mock turn") {
  const std::string pike_bin = find_pike_binary();
  if (pike_bin.empty()) {
    MESSAGE("Skipping host/pike JS Engine test: pike binary not found");
    return;
  }

  TempTree tmp;
  const fs::path ws = tmp.root / "ws";
  fs::create_directories(ws);
  ScopedEnv runtime_env("XDG_RUNTIME_DIR", (tmp.root / "run").string());
  ScopedEnv data_env("PIKE_DATA_DIR", (tmp.root / "data").string());
  ScopedEnv config_env("PIKE_CONFIG_DIR", (tmp.root / "config").string());
  ScopedEnv state_env("PIKE_STATE_DIR", (tmp.root / "state").string());
  ScopedEnv provider_env("PIKE_PROVIDER", "mock");
  ScopedEnv ext_sock_env("PIKE_DAEMON_SOCKET", "");

  ade::HostOptions js_host_opts;
  js_host_opts.pike_bin = pike_bin;
  auto pike_host = std::make_shared<ade::PikeHost>(js_host_opts);
  auto registry = std::make_shared<NativeRegistry>();
  ade::register_host_modules(*registry, pike_host);

  const std::string bundle = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";
import { ensureDaemon, probe, listWorkspaceSessions, connect, sendLine, close, on } from "host/pike";

const status = signal("starting");
const lines = [];
let connId = -1;
let closedSeen = false;

on("line", (p) => {
  if (p.connId !== connId) return;
  const f = JSON.parse(p.line);
  if (f.type === "event" && f.event === "snapshot") {
    lines.push("snapshot:" + f.revision);
    sendLine(connId, JSON.stringify({
      type: "request", id: "p1", command: "submit_prompt",
      params: { prompt: "Hello from JS", reject_if_busy: true }
    }));
  } else if (f.type === "event" && f.event === "patch") {
    const k = f.patch.kind;
    if (k === "assistant_text_delta") lines.push("delta:" + f.patch.text);
    if (k === "run_finished") {
      lines.push("finished:" + f.patch.outcome);
      close(connId);
    }
  }
});
on("closed", (p) => {
  if (p.connId === connId) {
    closedSeen = true;
    lines.push("closed");
    listWorkspaceSessions("__WS__").then((s) => {
      const arr = JSON.parse(s);
      lines.push("sessions:" + (arr.length >= 1));
      status.set(lines.join("|"));
    });
  }
});

async function main() {
  const st = await ensureDaemon();
  const pr = JSON.parse(await probe({ offline: true, cwd: "__WS__" }));
  lines.push("daemon:" + st.running + ":" + st.managed);
  lines.push("probe:" + (pr.protocol_version === 1));
  const c = await connect();
  connId = c.connId;
  lines.push("conn:" + (connId >= 1));
  await sendLine(connId, JSON.stringify({
    type: "request", id: "a1", command: "daemon_attach",
    params: { key: "js-e2e-session", protocol_version: 1, history_projection: "active_window",
              session_spec: { cwd: "__WS__", allow_interactions: true } }
  }));
}

main().catch((e) => status.set("ERROR:" + e.message));

mount(() => {
  const t = element("text");
  insert(t, () => status());
  return t;
});
)js";
  std::string js_all = bundle;
  const std::string ws_str = ws.string();
  size_t pos = 0;
  while ((pos = js_all.find("__WS__", pos)) != std::string::npos) {
    js_all.replace(pos, 6, ws_str);
    pos += ws_str.size();
  }

  std::mutex mu;
  std::condition_variable cv;
  std::string latest_text;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.registry = registry;
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
  cfg.on_mount = [&](MountBatch batch) {
    {
      std::lock_guard lock(mu);
      for (const auto& item : batch.items) {
        if (const auto* tl = std::get_if<MountSetTextLayout>(&item); tl && tl->layout) {
          latest_text = tl->layout->content.plain_text();
        }
      }
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    {
      std::lock_guard lock(mu);
      errors.push_back(std::move(err));
    }
    cv.notify_all();
  };

  {
    Engine engine(std::move(cfg));
    pike_host->set_engine(&engine);
    engine.load_module(js_all, "pike_js_e2e.js");
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(10), [&]() {
        return latest_text.find("sessions:true") != std::string::npos ||
               latest_text.find("ERROR:") != std::string::npos || !errors.empty();
      }));
      CHECK(errors.empty());
      CHECK(latest_text.find("daemon:true:true") != std::string::npos);
      CHECK(latest_text.find("probe:true") != std::string::npos);
      CHECK(latest_text.find("conn:true") != std::string::npos);
      CHECK(latest_text.find("snapshot:0") != std::string::npos);
      CHECK(latest_text.find("delta:Hello from the pike mock adapter.") != std::string::npos);
      CHECK(latest_text.find("finished:completed") != std::string::npos);
      CHECK(latest_text.find("closed") != std::string::npos);
      CHECK(latest_text.find("ERROR:") == std::string::npos);
    }
    pike_host->set_engine(nullptr);
    engine.stop();
  }
  pike_host->shutdown();
}

TEST_CASE("host/pike dynamic import() gracefully falls back when host/pike is absent") {
  {
    HeadlessEngine::Options opts;
    opts.registry = std::make_shared<NativeRegistry>();
    HeadlessEngine engine(std::move(opts));
    const char* js = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";
const mode = signal("pending");
import("host/pike").then(() => mode.set("pike")).catch(() => mode.set("simulator"));
mount(() => {
  const t = element("text");
  insert(t, () => mode());
  return t;
});
)js";
    auto r = engine.load_module(js, "fallback.js");
    REQUIRE_MESSAGE(r.js.ok, r.js.error);
    auto r2 = engine.advance_time(1);
    REQUIRE_MESSAGE(r2.js.ok, r2.js.error);
    NodeId text_id = kInvalidNodeId;
    for (const auto& item : r.batch.items) {
      if (const auto* cv = std::get_if<MountCreateView>(&item); cv && cv->kind == ViewKind::Text) {
        text_id = cv->id;
      }
    }
    REQUIRE(text_id != kInvalidNodeId);
    CHECK(engine.core().node_plain_text(text_id) == "simulator");
  }
  {
    TempTree tmp;
    auto registry = std::make_shared<NativeRegistry>();
    ade::register_host_modules(*registry, ade::HostOptions{});
    HeadlessEngine::Options opts;
    opts.registry = registry;
    HeadlessEngine engine(std::move(opts));
    const char* js = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";
const mode = signal("pending");
import("host/pike").then((m) => mode.set(typeof m.ensureDaemon === "function" ? "pike" : "bad"))
  .catch((e) => mode.set("err:" + e.message));
mount(() => {
  const t = element("text");
  insert(t, () => mode());
  return t;
});
)js";
    auto r = engine.load_module(js, "available.js");
    REQUIRE_MESSAGE(r.js.ok, r.js.error);
    NodeId text_id = kInvalidNodeId;
    for (const auto& item : r.batch.items) {
      if (const auto* cv = std::get_if<MountCreateView>(&item); cv && cv->kind == ViewKind::Text) {
        text_id = cv->id;
      }
    }
    REQUIRE(text_id != kInvalidNodeId);
    CHECK(engine.core().node_plain_text(text_id) == "pike");
  }
}

namespace {

std::string find_bun_binary() {
  if (const char* env = std::getenv("BUN_BIN"); env && *env != '\0') {
    if (::access(env, X_OK) == 0) return env;
  }
  const std::string home_bun = std::string(std::getenv("HOME") ? std::getenv("HOME") : "") +
                               "/.bun/bin/bun";
  if (::access(home_bun.c_str(), X_OK) == 0) return home_bun;
  const char* path_env = std::getenv("PATH");
  if (path_env) {
    std::string_view paths(path_env);
    size_t start = 0;
    while (start <= paths.size()) {
      size_t colon = paths.find(':', start);
      std::string_view dir = paths.substr(
          start, colon == std::string_view::npos ? std::string_view::npos : colon - start);
      fs::path candidate = fs::path(std::string(dir)) / "bun";
      if (::access(candidate.c_str(), X_OK) == 0) return candidate.string();
      if (colon == std::string_view::npos) break;
      start = colon + 1;
    }
  }
  return {};
}

fs::path find_cppsh_repo_root() {
  std::error_code ec;
  std::vector<fs::path> starts{fs::current_path(ec)};
  auto exe = fs::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    for (auto p = exe.parent_path(); !p.empty() && p.has_parent_path(); p = p.parent_path()) {
      starts.push_back(p);
      if (p == p.parent_path()) break;
    }
  }
  for (const auto& s : starts) {
    if (fs::exists(s / "tools" / "compiler" / "compile.ts", ec) &&
        fs::exists(s / "tests" / "fixtures" / "ade_pike_e2e.ts", ec)) {
      return s;
    }
  }
  return {};
}

bool compile_ts_bundle(const std::string& bun,
                       const fs::path& repo_root,
                       const fs::path& entry,
                       const fs::path& out_js) {
  std::vector<std::string> args = {
      bun,
      "run",
      (repo_root / "tools" / "compiler" / "compile.ts").string(),
      entry.string(),
      "-o",
      out_js.string(),
  };
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);

  pid_t pid = ::fork();
  if (pid < 0) return false;
  if (pid == 0) {
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) ::close(devnull);
    }
    ::execv(bun.c_str(), argv.data());
    _exit(127);
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::string sse_tool_delta(int index,
                           const std::string& id,
                           const std::string& name,
                           const std::string& args_json) {
  return "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":" +
         std::to_string(index) + ",\"id\":" + json_str(id) +
         ",\"type\":\"function\",\"function\":{\"name\":" + json_str(name) +
         ",\"arguments\":" + json_str(args_json) + "}}]}}]}\n\n";
}

std::string sse_text_delta(const std::string& text, const std::string& reasoning = {}) {
  std::string d = "{";
  if (!reasoning.empty()) d += "\"reasoning_content\":" + json_str(reasoning) + ",";
  if (!text.empty()) d += "\"content\":" + json_str(text) + ",";
  d.pop_back();
  d += "}";
  return "data: {\"choices\":[{\"index\":0,\"delta\":" + d + "}]}\n\n";
}

std::string sse_finish(const std::string& reason, int prompt_tokens, int completion_tokens) {
  return "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":" +
         json_str(reason) + "}],\"usage\":{\"prompt_tokens\":" +
         std::to_string(prompt_tokens) + ",\"completion_tokens\":" +
         std::to_string(completion_tokens) + ",\"total_tokens\":" +
         std::to_string(prompt_tokens + completion_tokens) + "}}\n\ndata: [DONE]\n\n";
}

}  // namespace

TEST_CASE("cppsh-ade UI controller end-to-end against real Pike (approval, ask_user, plan, queue/steer/stop/resume)") {
  const std::string pike_bin = find_pike_binary();
  const std::string bun_bin = find_bun_binary();
  const fs::path repo_root = find_cppsh_repo_root();
  if (pike_bin.empty() || bun_bin.empty() || repo_root.empty()) {
    MESSAGE("Skipping ADE UI E2E test: pike, bun, or repo root not found");
    return;
  }

  TempTree tmp;
  const fs::path ws = tmp.root / "ws";
  const fs::path sse_dir = tmp.root / "sse";
  fs::create_directories(ws);
  fs::create_directories(sse_dir);

  // Turn 0: reasoning + update_todo + propose_plan + bash (requires approval).
  {
    const std::string todo_args =
        R"({"explanation":"M1 plan","items":[{"id":"1","text":"Draft plan","status":"completed"},{"id":"2","text":"Run bash","status":"in_progress"}]})";
    const std::string plan_args =
        R"({"title":"M1 Plan","plan_markdown":"# M1 Plan\n- Approve\n- Verify\n"})";
    const std::string bash_args = R"({"command":"printf 'approved-tail-ok'"})";
    std::ofstream(sse_dir / "turn-0.sse")
        << sse_text_delta("", "Planning the work...")
        << sse_tool_delta(0, "c_todo", "update_todo", todo_args)
        << sse_tool_delta(1, "c_plan", "propose_plan", plan_args)
        << sse_tool_delta(2, "c_bash", "bash", bash_args)
        << sse_finish("tool_calls", 120, 40);
  }
  // Turn 1: ask_user structured question.
  {
    const std::string ask_args =
        R"({"questions":[{"id":"q_mode","header":"Mode","question":"Pick mode","options":[{"label":"Fast","description":"Fast","value":"fast"},{"label":"Safe","description":"Safe","value":"safe"}],"allow_custom_answer":false,"required":true}]})";
    std::ofstream(sse_dir / "turn-1.sse")
        << sse_tool_delta(0, "c_ask", "ask_user", ask_args)
        << sse_finish("tool_calls", 150, 20);
  }
  // Turn 2: final text for first prompt.
  std::ofstream(sse_dir / "turn-2.sse")
      << sse_text_delta("All tasks completed successfully.")
      << sse_finish("stop", 200, 30);
  // Turn 3: slow bash (auto-approved by session grant) for queue/steer/stop.
  std::ofstream(sse_dir / "turn-3.sse")
      << sse_tool_delta(0, "c_slow", "bash", R"({"command":"sleep 1.5 && printf 'slow-ok'"})")
      << sse_finish("tool_calls", 220, 25);
  // Turn 4: resumed turn.
  std::ofstream(sse_dir / "turn-4.sse")
      << sse_text_delta("Resumed after interrupt.")
      << sse_finish("stop", 240, 20);

  const fs::path out_js = tmp.root / "e2e_bundle.js";
  REQUIRE(compile_ts_bundle(
      bun_bin, repo_root, repo_root / "tests" / "fixtures" / "ade_pike_e2e.ts", out_js));
  std::ifstream ifs(out_js, std::ios::binary);
  std::string bundle((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  REQUIRE_FALSE(bundle.empty());

  ScopedEnv runtime_env("XDG_RUNTIME_DIR", (tmp.root / "run").string());
  ScopedEnv data_env("PIKE_DATA_DIR", (tmp.root / "data").string());
  ScopedEnv config_env("PIKE_CONFIG_DIR", (tmp.root / "config").string());
  ScopedEnv state_env("PIKE_STATE_DIR", (tmp.root / "state").string());
  ScopedEnv provider_env("PIKE_PROVIDER", "mock");
  ScopedEnv sse_env("PIKE_MOCK_SSE_DIR", sse_dir.string());
  ScopedEnv ext_sock_env("PIKE_DAEMON_SOCKET", "");

  ade::HostOptions host_opts;
  host_opts.pike_bin = pike_bin;
  auto pike_host = std::make_shared<ade::PikeHost>(host_opts);
  auto registry = std::make_shared<NativeRegistry>();
  ade::register_host_modules(*registry, pike_host);

  std::mutex mu;
  std::condition_variable cv;
  std::string latest_text;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.registry = registry;
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
  cfg.on_mount = [&](MountBatch batch) {
    {
      std::lock_guard lock(mu);
      for (const auto& item : batch.items) {
        if (const auto* tl = std::get_if<MountSetTextLayout>(&item); tl && tl->layout) {
          latest_text = tl->layout->content.plain_text();
        }
      }
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    {
      std::lock_guard lock(mu);
      errors.push_back(std::move(err));
    }
    cv.notify_all();
  };

  {
    Engine engine(std::move(cfg));
    pike_host->set_engine(&engine);
    engine.load_module("globalThis.__ADE_E2E_CWD = " + json_str(ws.string()) + ";\n" + bundle,
                       "ade_pike_e2e.js");
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(20), [&]() {
        return latest_text.starts_with("OK|") || latest_text.starts_with("ERROR:") ||
               !errors.empty();
      }));
      for (const auto& e : errors) MESSAGE("JS ERROR: ", e);
      CHECK(errors.empty());
      CHECK_MESSAGE(latest_text.find("ERROR:") == std::string::npos, latest_text);
      CHECK(latest_text.find("OK|init:true:pike:true") != std::string::npos);
      CHECK(latest_text.find("attached:true:approval_required") != std::string::npos);
      CHECK(latest_text.find("controls:mock/mock:low:approval_required") != std::string::npos);
      CHECK(latest_text.find("approval:tool_approval:bash") != std::string::npos);
      CHECK(latest_text.find("mid:reasoning=true:plan=true") != std::string::npos);
      CHECK(latest_text.find("question:structured_question") != std::string::npos);
      CHECK(latest_text.find("turn1:text=true:bash=done:true:todo=true:telemetry=true") !=
            std::string::npos);
      CHECK(latest_text.find("queue:follow_up:queued follow-up") != std::string::npos);
      CHECK(latest_text.find("stopped:aborted:canResume=true") != std::string::npos);
      CHECK(latest_text.find("resumed:done:true") != std::string::npos);
      CHECK(latest_text.find("disposed:true") != std::string::npos);
    }
    pike_host->set_engine(nullptr);
    engine.stop();
  }
  pike_host->shutdown();
}

TEST_CASE("cppsh-ade M2 workflow E2E: Project -> Worktree -> $skill + attachments -> Pike turn -> Diff/Preview -> switch_branch -> Settle cleanup") {
  const std::string pike_bin = find_pike_binary();
  const std::string bun_bin = find_bun_binary();
  const fs::path repo_root = find_cppsh_repo_root();
  if (pike_bin.empty() || bun_bin.empty() || repo_root.empty()) {
    MESSAGE("Skipping ADE M2 E2E test: pike, bun, or repo root not found");
    return;
  }

  TempTree tmp;
  const fs::path ws = tmp.root / "project";
  const fs::path sse_dir = tmp.root / "sse";
  fs::create_directories(ws);
  fs::create_directories(sse_dir);

  // Initialize a real git repository on branch `main`.
  auto run_git = [&](std::vector<std::string> args) {
    std::vector<std::string> argv{"git", "-c", "user.email=ade@test.local", "-c", "user.name=ADE Test"};
    for (auto& a : args) argv.push_back(std::move(a));
    ade::RunProcessOptions ropts;
    ropts.cwd = ws.string();
    return ade::run_process(argv, ropts);
  };
  REQUIRE(run_git({"init", "-b", "main", "."}).exit_code == 0);
  std::ofstream(ws / "README.md") << "hello ade\n";
  REQUIRE(run_git({"add", "."}).exit_code == 0);
  REQUIRE(run_git({"commit", "-m", "initial"}).exit_code == 0);

  // Turn 0: write a new file inside the worktree via bash (requires approval).
  std::ofstream(sse_dir / "turn-0.sse")
      << sse_tool_delta(0, "c_m2_bash", "bash",
                        R"({"command":"printf 'export const m2 = true;\\n' > m2-feature.ts && printf 'm2-ok'"})")
      << sse_finish("tool_calls", 100, 20);
  // Turn 1: final assistant text.
  std::ofstream(sse_dir / "turn-1.sse")
      << sse_text_delta("Created m2-feature.ts in the worktree.")
      << sse_finish("stop", 140, 25);

  const fs::path out_js = tmp.root / "m2_e2e_bundle.js";
  REQUIRE(compile_ts_bundle(
      bun_bin, repo_root, repo_root / "tests" / "fixtures" / "ade_m2_e2e.ts", out_js));
  std::ifstream ifs(out_js, std::ios::binary);
  std::string bundle((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  REQUIRE_FALSE(bundle.empty());

  ScopedEnv runtime_env("XDG_RUNTIME_DIR", (tmp.root / "run").string());
  ScopedEnv data_env("PIKE_DATA_DIR", (tmp.root / "data").string());
  ScopedEnv config_env("PIKE_CONFIG_DIR", (tmp.root / "config").string());
  ScopedEnv state_env("PIKE_STATE_DIR", (tmp.root / "state").string());
  ScopedEnv provider_env("PIKE_PROVIDER", "mock");
  ScopedEnv sse_env("PIKE_MOCK_SSE_DIR", sse_dir.string());
  ScopedEnv ext_sock_env("PIKE_DAEMON_SOCKET", "");

  ade::HostOptions host_opts;
  host_opts.pike_bin = pike_bin;
  auto pike_host = std::make_shared<ade::PikeHost>(host_opts);
  host_opts.worker_pool = pike_host->worker_pool();
  auto fs_host = std::make_shared<ade::FsHost>(host_opts);
  auto registry = std::make_shared<NativeRegistry>();
  ade::register_host_pike(*registry, pike_host);
  ade::register_host_git(*registry, host_opts.worker_pool);
  ade::register_host_fs(*registry, fs_host);

  std::mutex mu;
  std::condition_variable cv;
  std::string latest_text;
  std::vector<std::string> errors;

  Engine::Config cfg;
  cfg.registry = registry;
  cfg.text_engine_factory = []() { return std::make_shared<linux_platform::PangoTextEngine>(); };
  cfg.on_mount = [&](MountBatch batch) {
    {
      std::lock_guard lock(mu);
      for (const auto& item : batch.items) {
        if (const auto* tl = std::get_if<MountSetTextLayout>(&item); tl && tl->layout) {
          latest_text = tl->layout->content.plain_text();
        }
      }
    }
    cv.notify_all();
  };
  cfg.on_error = [&](std::string err) {
    {
      std::lock_guard lock(mu);
      errors.push_back(std::move(err));
    }
    cv.notify_all();
  };

  {
    Engine engine(std::move(cfg));
    pike_host->set_engine(&engine);
    fs_host->set_engine(&engine);
    struct DetachGuard {
      std::shared_ptr<ade::PikeHost> pike;
      std::shared_ptr<ade::FsHost> fs;
      ~DetachGuard() {
        fs->set_engine(nullptr);
        pike->set_engine(nullptr);
      }
    } detach{pike_host, fs_host};

    engine.load_module("globalThis.__ADE_M2_CWD = " + json_str(ws.string()) + ";\n" + bundle,
                       "ade_m2_e2e.js");
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, std::chrono::seconds(25), [&]() {
        return latest_text.starts_with("OK|") || latest_text.starts_with("ERROR:") ||
               !errors.empty();
      }));
      for (const auto& e : errors) MESSAGE("JS ERROR: ", e);
      CHECK(errors.empty());
      CHECK_MESSAGE(latest_text.find("ERROR:") == std::string::npos, latest_text);
      CHECK(latest_text.find("OK|project:true|init:true|skills:true|worktree:true:Active") !=
            std::string::npos);
      CHECK(latest_text.find("turn:Active:true|git-diff:true|preview:true|rollback:true|settled-cleanup:true|disposed:true") !=
            std::string::npos);
    }
    fs_host->shutdown();
    engine.stop();
  }
  pike_host->shutdown();
}
