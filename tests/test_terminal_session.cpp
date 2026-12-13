#include <doctest/doctest.h>

#if CPPSH_ADE_HAS_TERMINAL

#include "cppsh/engine/engine.hpp"
#include "terminal_session.hpp"

#include <poll.h>

#include <chrono>
#include <string>
#include <thread>

using namespace cppsh;
using namespace cppsh::ade;

namespace {

bool wait_for_exit(TerminalSession& session, int timeout_ms = 3000) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    int fd = session.master_fd();
    if (fd >= 0) {
      struct pollfd pfd {};
      pfd.fd = fd;
      pfd.events = POLLIN | POLLHUP | POLLERR;
      poll(&pfd, 1, 25);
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
const closed = term.close("s1");
const idsAfter = term.list();

globalThis.__termCheck = { avail, idsBefore, wrote, cleared, closed, idsAfter };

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
