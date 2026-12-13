#include <doctest/doctest.h>

#if CPPSH_ADE_HAS_TERMINAL

#include "cppsh/engine/engine.hpp"
#include "terminal_session.hpp"

#include <poll.h>
#include <sys/wait.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace cppsh;
using namespace cppsh::ade;

namespace {

bool wait_for_exit(TerminalSession& session, int timeout_ms = 3000) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    struct pollfd pfds[2]{};
    nfds_t nfds = 0;
    int mfd = session.master_fd();
    int pfd = session.has_exited() ? -1 : session.pid_fd();
    if (mfd >= 0) {
      pfds[nfds].fd = mfd;
      pfds[nfds].events = POLLIN | POLLHUP | POLLERR;
      ++nfds;
    }
    if (pfd >= 0) {
      pfds[nfds].fd = pfd;
      pfds[nfds].events = POLLIN | POLLHUP | POLLERR;
      ++nfds;
    }
    if (nfds > 0) {
      poll(pfds, nfds, 25);
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    session.read_available();
    if (session.has_exited()) return true;
  }
  return session.has_exited();
}

}  // namespace

TEST_CASE("TerminalSession parses TrueColor, attributes, OSC title, and scrollback") {
  TerminalSession session("unit-vt");
  session.resize(4, 30);

  // Feed 6 lines so top lines roll into scrollback, with TrueColor RGB and OSC 0 title.
  session.feed_vt_bytes_for_test(
      "\x1b]0;build-shell\x07"
      "line-0\r\n"
      "line-1\r\n"
      "line-2\r\n"
      "\x1b[1;4;38;2;255;100;50mRGB-BOLD\x1b[0m\r\n"
      "line-4\r\n"
      "line-5");

  CHECK(session.title() == "build-shell");
  CHECK(session.scrollback_lines() >= 2);

  // Inspect live viewport (scroll_offset = 0)
  TerminalViewportSnapshot snap;
  session.snapshot_viewport(0, snap);
  REQUIRE(snap.rows == 4);
  REQUIRE(snap.cols == 30);

  // Locate "RGB-BOLD" across scrollback + screen via extract_text
  std::string all_text = session.extract_text(0, 0, session.total_lines() - 1, 29);
  CHECK(all_text.find("line-0") != std::string::npos);
  CHECK(all_text.find("RGB-BOLD") != std::string::npos);
  CHECK(all_text.find("line-5") != std::string::npos);

  // Verify TrueColor + bold + underline attributes on the "RGB-BOLD" row
  bool found_rgb_cell = false;
  for (const auto& row : snap.lines) {
    if (!row.cells.empty() && row.cells[0].chars[0] == 'R') {
      CHECK(row.cells[0].fg == TerminalRgb{255, 100, 50});
      CHECK(row.cells[0].bold);
      CHECK(row.cells[0].underline);
      found_rgb_cell = true;
    }
  }
  CHECK(found_rgb_cell);
}

TEST_CASE("TerminalSession spawns real POSIX PTY, captures output and exit code cleanly") {
  TerminalSession session("unit-pty");
  bool saw_exit_cb = false;
  int cb_code = -1;
  TerminalCallbacks cbs;
  cbs.on_exit = [&](int code) {
    saw_exit_cb = true;
    cb_code = code;
  };
  session.set_callbacks(std::move(cbs));

  TerminalStartOptions opts;
  opts.shell = "/bin/sh";
  opts.args = {"-c", "printf 'hello-pty-42\\n'; exit 7"};
  opts.rows = 10;
  opts.cols = 60;
  REQUIRE(session.start(opts));

  REQUIRE(wait_for_exit(session, 3000));
  CHECK(session.has_exited());
  CHECK(session.exit_code() == 7);
  CHECK(saw_exit_cb);
  CHECK(cb_code == 7);

  std::string text = session.extract_text(0, 0, session.total_lines() - 1, 59);
  CHECK(text.find("hello-pty-42") != std::string::npos);

  session.stop();
}

TEST_CASE("TerminalSession waits for child exit status when PTY slave closes before exit") {
  TerminalSession session("unit-pty-eof-race");
  int cb_code = -1;
  bool saw_exit_cb = false;
  TerminalCallbacks cbs;
  cbs.on_exit = [&](int code) {
    saw_exit_cb = true;
    cb_code = code;
  };
  session.set_callbacks(std::move(cbs));

  TerminalStartOptions opts;
  opts.shell = "/bin/sh";
  // Closing all stdio descriptors triggers EIO/POLLHUP on the PTY master while
  // the child is still running (sleep 0.05), reproducing the exit_files vs
  // exit_notify race deterministically (SIGHUP ignored so it can exit 7).
  opts.args = {"-c", "trap '' HUP; exec 0<&- 1>&- 2>&-; sleep 0.05; exit 7"};
  opts.rows = 10;
  opts.cols = 60;
  REQUIRE(session.start(opts));

  REQUIRE(wait_for_exit(session, 3000));
  CHECK(session.has_exited());
  CHECK_FALSE(session.is_running());
  CHECK(session.exit_code() == 7);
  CHECK(saw_exit_cb);
  CHECK(cb_code == 7);

  errno = 0;
  CHECK(waitpid(-1, nullptr, WNOHANG) == -1);
  CHECK(errno == ECHILD);
}

TEST_CASE("TerminalSession detects shell exit while background child still holds PTY open") {
  TerminalSession session("unit-pty-grandchild");
  TerminalStartOptions opts;
  opts.shell = "/bin/bash";
  opts.args = {"-c", "sleep 0.5 & exit 7"};
  opts.rows = 10;
  opts.cols = 60;
  REQUIRE(session.start(opts));

  // The shell exits immediately; the background `sleep` keeps the PTY slave open.
  // Exit detection must come from child termination, not PTY EOF alone.
  REQUIRE(wait_for_exit(session, 250));
  CHECK(session.has_exited());
  CHECK(session.exit_code() == 7);

  errno = 0;
  CHECK(waitpid(-1, nullptr, WNOHANG) == -1);
  CHECK(errno == ECHILD);
}

TEST_CASE("TerminalSession interactive shell exits and reports real status when typing exit") {
  for (int iter = 0; iter < 20; ++iter) {
    TerminalSession session("unit-pty-exit");
    int cb_code = -1;
    bool saw_exit_cb = false;
    TerminalCallbacks cbs;
    cbs.on_exit = [&](int code) {
      saw_exit_cb = true;
      cb_code = code;
    };
    session.set_callbacks(std::move(cbs));

    TerminalStartOptions opts;
    opts.shell = "/bin/bash";
    opts.args = {"--norc", "--noprofile"};
    opts.rows = 10;
    opts.cols = 60;
    REQUIRE(session.start(opts));
    REQUIRE(session.is_running());

    session.write_bytes("exit 7\n");

    REQUIRE(wait_for_exit(session, 3000));
    CHECK(session.has_exited());
    CHECK_FALSE(session.is_running());
    CHECK(session.exit_code() == 7);
    CHECK(saw_exit_cb);
    CHECK(cb_code == 7);

    // Once exited, the child must be fully reaped (no lingering zombie).
    errno = 0;
    CHECK(waitpid(-1, nullptr, WNOHANG) == -1);
    CHECK(errno == ECHILD);
  }
}

TEST_CASE("TerminalManager background poller emits title/exit events off-thread") {
  auto manager = std::make_shared<TerminalManager>();

  struct RecordedEvent {
    std::string name;
    std::string session_id;
    std::string title;
    int exit_code = -1;
  };
  std::mutex ev_mu;
  std::condition_variable ev_cv;
  std::vector<RecordedEvent> events;

  manager->set_event_sink([&](const std::string& name, NativeValue payload) {
    RecordedEvent rec;
    rec.name = name;
    if (payload.is_object()) {
      const auto& obj = payload.as_object();
      if (auto it = obj.find("sessionId"); it != obj.end() && it->second.is_string()) {
        rec.session_id = it->second.as_string();
      }
      if (auto it = obj.find("title"); it != obj.end() && it->second.is_string()) {
        rec.title = it->second.as_string();
      }
      if (auto it = obj.find("exitCode"); it != obj.end() && it->second.is_number()) {
        rec.exit_code = static_cast<int>(it->second.as_number());
      }
    }
    {
      std::lock_guard<std::mutex> lock(ev_mu);
      events.push_back(std::move(rec));
    }
    ev_cv.notify_all();
  });

  // 1) Normal shell emitting OSC title and exiting with status 9.
  TerminalStartOptions opts1;
  opts1.shell = "/bin/sh";
  opts1.args = {"-c", "printf '\\033]0;bg-shell\\007'; exit 9"};
  auto s1 = manager->get_or_create("bg-1", opts1);
  REQUIRE(s1 != nullptr);

  // 2) Shell exiting while a background grandchild holds the PTY slave open.
  TerminalStartOptions opts2;
  opts2.shell = "/bin/bash";
  opts2.args = {"-c", "sleep 0.5 & exit 5"};
  auto s2 = manager->get_or_create("bg-2", opts2);
  REQUIRE(s2 != nullptr);

  {
    std::unique_lock<std::mutex> lock(ev_mu);
    auto has_exit = [&](const std::string& sid) {
      for (const auto& e : events) {
        if (e.name == "exit" && e.session_id == sid) return true;
      }
      return false;
    };
    REQUIRE(ev_cv.wait_for(lock, std::chrono::milliseconds(2000), [&]() {
      return has_exit("bg-1") && has_exit("bg-2");
    }));
  }

  bool saw_title = false;
  int bg1_code = -1;
  int bg2_code = -1;
  {
    std::lock_guard<std::mutex> lock(ev_mu);
    for (const auto& e : events) {
      if (e.name == "title" && e.session_id == "bg-1" && e.title == "bg-shell") {
        saw_title = true;
      }
      if (e.name == "exit" && e.session_id == "bg-1") bg1_code = e.exit_code;
      if (e.name == "exit" && e.session_id == "bg-2") bg2_code = e.exit_code;
    }
  }
  CHECK(saw_title);
  CHECK(bg1_code == 9);
  CHECK(bg2_code == 5);

  // Restart a session cleanly while the poller is running, then close it.
  REQUIRE(manager->restart("bg-1"));
  CHECK(manager->clear("bg-1"));
  CHECK(manager->close("bg-1"));
  CHECK(manager->close("bg-2"));
  manager->shutdown_all();
}

TEST_CASE("TerminalManager and host/terminal NativeRegistry bridge manage sessions cleanly") {
  auto manager = std::make_shared<TerminalManager>();
  TerminalStartOptions opts;
  opts.shell = "/bin/sh";
  opts.args = {"-c", "cat"};
  opts.rows = 8;
  opts.cols = 40;
  bool created = false;
  auto sess = manager->get_or_create("s1", opts, &created);
  REQUIRE(created);
  REQUIRE(sess != nullptr);
  REQUIRE(sess->is_running());

  auto registry = std::make_shared<NativeRegistry>();
  register_host_terminal(*registry, manager);

  HeadlessEngine::Options eng_opts;
  eng_opts.initial_viewport = Size{320.0f, 200.0f};
  eng_opts.registry = registry;
  HeadlessEngine engine(std::move(eng_opts));
  constexpr const char* kJs = R"js(
import * as term from "host/terminal";
import { mount } from "cppsh";
import { element, prop } from "cppsh:rt";

const avail = term.available();
const idsBefore = term.list();
const wrote = term.write("s1", "ping-from-js\n");
const cleared = term.clear("s1");
const restarted = term.restart("s1");
const closed = term.close("s1");
const idsAfter = term.list();

globalThis.__termCheck = { avail, idsBefore, wrote, cleared, restarted, closed, idsAfter };

mount(() => {
  const root = element("view");
  prop(root, "style", { width: 320, height: 200 });
  return root;
});
)js";

  auto init = engine.load_module(kJs, "term_bridge.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  CHECK(manager->list_ids().empty());
  CHECK(manager->find("s1") == nullptr);
  manager->shutdown_all();
}

#endif  // CPPSH_ADE_HAS_TERMINAL
