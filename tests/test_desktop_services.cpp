#include "cppsh/core/core.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/linux_desktop_services.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

using namespace cppsh;

TEST_CASE("Desktop Window props: decoration, CSD titlebar, resizable, maximized, fullscreen") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, append } from "cppsh:rt";

const isMax = signal(false);
const isFull = signal(false);
const isDecorated = signal(false);

mount(() => {
  const toggleBtn = element("view");
  prop(toggleBtn, "onPress", () => {
    isMax.set(!isMax());
    isFull.set(true);
    isDecorated.set(true);
  });

  const mainWin = Window({
    id: "main",
    title: "ADE Workspace",
    width: 1200,
    height: 800,
    get decorated() { return isDecorated(); },
    resizable: false,
    get maximized() { return isMax(); },
    get fullscreen() { return isFull(); },
    titlebarStyle: "custom",
    titlebarHeight: 38,
    children: toggleBtn,
  });

  const auxWin = Window({
    id: "inspector",
    title: "Inspector",
    width: 480,
    height: 600,
    customTitlebar: true,
    decorated: true,
    resizable: true,
  });

  const root = element("view");
  append(root, mainWin);
  append(root, auxWin);
  return root;
});
)js";

  HeadlessEngine engine(nullptr, Size{1200.0f, 800.0f});
  auto init = engine.load_module(kBundle, "window_props.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId main_win_id = kInvalidNodeId;
  NodeId aux_win_id = kInvalidNodeId;
  NodeId btn_id = kInvalidNodeId;
  WindowProps main_wp{};
  WindowProps aux_wp{};

  for (const auto& item : init.batch.items) {
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) btn_id = m->id;
    }
    if (auto* wp = std::get_if<MountSetWindowProps>(&item)) {
      if (wp->props.id == "main") {
        main_win_id = wp->id;
        main_wp = wp->props;
      } else if (wp->props.id == "inspector") {
        aux_win_id = wp->id;
        aux_wp = wp->props;
      }
    }
  }

  REQUIRE(main_win_id != kInvalidNodeId);
  REQUIRE(aux_win_id != kInvalidNodeId);
  REQUIRE(btn_id != kInvalidNodeId);

  CHECK(main_wp.is_primary == true);
  CHECK(main_wp.title == "ADE Workspace");
  CHECK(main_wp.decorated == false);
  CHECK(main_wp.resizable == false);
  CHECK(main_wp.maximized == false);
  CHECK(main_wp.fullscreen == false);
  CHECK(main_wp.titlebar_style == TitlebarStyle::Custom);
  CHECK(main_wp.titlebar_height == doctest::Approx(38.0f));

  CHECK(aux_wp.is_primary == false);
  CHECK(aux_wp.decorated == true);
  CHECK(aux_wp.resizable == true);
  CHECK_FALSE(aux_wp.maximized.has_value());
  CHECK_FALSE(aux_wp.fullscreen.has_value());
  CHECK(aux_wp.titlebar_style == TitlebarStyle::Custom);

  // Trigger reactive update of maximized / fullscreen / decorated
  auto turn = engine.dispatch_press(btn_id);
  REQUIRE_MESSAGE(turn.js.ok, turn.js.error);

  bool saw_update = false;
  for (const auto& item : turn.batch.items) {
    if (auto* wp = std::get_if<MountSetWindowProps>(&item)) {
      if (wp->id == main_win_id) {
        saw_update = true;
        CHECK(wp->props.maximized == true);
        CHECK(wp->props.fullscreen == true);
        CHECK(wp->props.decorated == true);
      }
    }
  }
  CHECK(saw_update);
}

TEST_CASE("Desktop OS file drop: onFileDrop on Window and View") {
  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import { Window } from "cppsh/desktop";
import { element, prop, append, insert, text } from "cppsh:rt";

const summary = signal("none");

mount(() => {
  const dropZone = element("view");
  prop(dropZone, "style", { width: 200, height: 100 });
  prop(dropZone, "onFileDrop", (ev) => {
    summary.set(`view:${ev.paths.join(",")}|${ev.uris.join(",")}|${ev.x},${ev.y}`);
  });

  const label = element("text");
  insert(label, () => summary());
  append(dropZone, label);

  return Window({
    id: "main",
    title: "Drop Test",
    onFileDrop: (ev) => {
      summary.set(`win:${ev.paths.join(",")}|${ev.uris.join(",")}|${ev.x},${ev.y}`);
    },
    children: dropZone,
  });
});
)js";

  HeadlessEngine engine(nullptr, Size{600.0f, 400.0f});
  auto init = engine.load_module(kBundle, "drop.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId win_id = kInvalidNodeId;
  NodeId view_id = kInvalidNodeId;
  NodeId text_id = kInvalidNodeId;
  std::unordered_map<NodeId, ViewKind> kinds;
  for (const auto& item : init.batch.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      kinds[c->id] = c->kind;
      if (c->kind == ViewKind::Text) text_id = c->id;
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kFileDrop)) {
        if (kinds[m->id] == ViewKind::Window) win_id = m->id;
        if (kinds[m->id] == ViewKind::View) view_id = m->id;
      }
    }
  }

  REQUIRE(win_id != kInvalidNodeId);
  REQUIRE(view_id != kInvalidNodeId);
  REQUIRE(text_id != kInvalidNodeId);

  FileDropEvent ev1;
  ev1.paths = {"/tmp/a.png", "/tmp/b.md"};
  ev1.uris = {"file:///tmp/a.png", "file:///tmp/b.md"};
  ev1.x = 42.5f;
  ev1.y = 88.0f;

  auto t1 = engine.dispatch_file_drop(view_id, ev1);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);
  CHECK(engine.core().node_plain_text(text_id) ==
        "view:/tmp/a.png,/tmp/b.md|file:///tmp/a.png,file:///tmp/b.md|42.5,88");

  FileDropEvent ev2;
  ev2.paths = {"/home/user/repo"};
  ev2.uris = {"file:///home/user/repo"};
  ev2.x = 10.0f;
  ev2.y = 20.0f;

  auto t2 = engine.dispatch_file_drop(win_id, ev2);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(engine.core().node_plain_text(text_id) ==
        "win:/home/user/repo|file:///home/user/repo|10,20");
}

TEST_CASE("DesktopServices seam: dialogs, openExternal, notify, and imperative window actions") {
  std::vector<OpenFileDialogOptions> open_file_calls;
  std::vector<OpenFolderDialogOptions> open_folder_calls;
  std::vector<SaveFileDialogOptions> save_file_calls;
  std::vector<std::string> external_uris;
  std::vector<NotificationOptions> notifications;
  std::vector<WindowActionRequest> window_actions;

  bool cancel_next_open = false;

  DesktopServices svc;
  svc.open_file_dialog = [&](OpenFileDialogOptions opts,
                             std::function<void(DesktopPathsResult)> done) {
    open_file_calls.push_back(opts);
    if (cancel_next_open) {
      done(DesktopPathsResult::cancel());
    } else {
      done(DesktopPathsResult::ok_paths({"/work/readme.md", "/work/src/app.tsx"}));
    }
  };
  svc.open_folder_dialog = [&](OpenFolderDialogOptions opts,
                               std::function<void(DesktopPathsResult)> done) {
    open_folder_calls.push_back(opts);
    done(DesktopPathsResult::ok_paths({"/work/project"}));
  };
  svc.save_file_dialog = [&](SaveFileDialogOptions opts,
                             std::function<void(DesktopPathResult)> done) {
    save_file_calls.push_back(opts);
    if (opts.default_name == "cancel.txt") {
      done(DesktopPathResult::cancel());
    } else {
      done(DesktopPathResult::ok_path("/work/output.patch"));
    }
  };
  svc.open_external = [&](std::string uri, std::function<void(DesktopVoidResult)> done) {
    external_uris.push_back(uri);
    if (uri == "bad://fail") {
      done(DesktopVoidResult::fail("unsupported scheme"));
    } else {
      done(DesktopVoidResult::success());
    }
  };
  svc.notify = [&](NotificationOptions opts, std::function<void(DesktopVoidResult)> done) {
    notifications.push_back(std::move(opts));
    done(DesktopVoidResult::success());
  };
  svc.window_action = [&](WindowActionRequest req, std::function<void(DesktopVoidResult)> done) {
    window_actions.push_back(std::move(req));
    done(DesktopVoidResult::success());
  };

  constexpr const char* kBundle = R"js(
import { mount, signal } from "cppsh";
import {
  Window,
  openFileDialog,
  openFolderDialog,
  saveFileDialog,
  openExternal,
  notify,
  maximizeWindow,
  unmaximizeWindow,
  minimizeWindow,
  fullscreenWindow,
  unfullscreenWindow,
  requestAttention,
  windowAction,
} from "cppsh/desktop";
import { element, prop, append, insert } from "cppsh:rt";

const status = signal("idle");
let winHandle = null;

async function runAll() {
  const files = await openFileDialog({
    title: "Attach files",
    defaultPath: "/work",
    acceptLabel: "Attach",
    multiple: true,
    filters: [{ name: "Markdown", extensions: ["md"], mimeTypes: ["text/markdown"] }],
  });
  const folder = await openFolderDialog({ title: "Pick Workspace", defaultPath: "/work" });
  const saved = await saveFileDialog({
    title: "Export Diff",
    defaultPath: "/work",
    defaultName: "changes.patch",
    filters: [{ name: "Patch", extensions: ["patch", "diff"] }],
  });
  const cancelledSave = await saveFileDialog({ defaultName: "cancel.txt" });

  await openExternal("https://example.com/docs");
  let extErr = "";
  try {
    await openExternal("bad://fail");
  } catch (e) {
    extErr = e.message;
  }

  await notify({
    id: "agent-done",
    title: "Build Complete",
    body: "All checks passed",
    icon: "emblem-ok-symbolic",
    priority: "high",
  });
  await notify("Short Title", "Short Body");

  await maximizeWindow();
  await unmaximizeWindow("main");
  await minimizeWindow(winHandle);
  await fullscreenWindow();
  await unfullscreenWindow();
  await requestAttention("main");
  await windowAction("close", "aux");

  status.set(
    [
      files ? files.join("+") : "null",
      folder ? folder.join("+") : "null",
      saved ?? "null",
      cancelledSave === null ? "cancelled" : saved,
      extErr,
    ].join("|")
  );
}

async function runCancelOpen() {
  const res = await openFileDialog({ title: "Cancel Test" });
  status.set(res === null ? "open-cancelled" : "unexpected");
}

mount(() => {
  const runBtn = element("view");
  prop(runBtn, "onPress", () => { void runAll(); });

  const cancelBtn = element("view");
  prop(cancelBtn, "onPress", () => { void runCancelOpen(); });

  const label = element("text");
  insert(label, () => status());

  const box = element("view");
  append(box, runBtn);
  append(box, cancelBtn);
  append(box, label);

  return Window({
    id: "main",
    title: "Desktop Test",
    ref: (el) => { winHandle = el; },
    children: box,
  });
});
)js";

  HeadlessEngine::Options opts;
  opts.initial_viewport = Size{800.0f, 600.0f};
  opts.desktop_services = svc;

  HeadlessEngine engine(opts);
  auto init = engine.load_module(kBundle, "desktop_services.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  std::vector<NodeId> press_nodes;
  NodeId text_id = kInvalidNodeId;
  NodeId win_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      if (c->kind == ViewKind::Text) text_id = c->id;
      if (c->kind == ViewKind::Window) win_id = c->id;
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) press_nodes.push_back(m->id);
    }
  }
  REQUIRE(press_nodes.size() == 2);
  REQUIRE(text_id != kInvalidNodeId);
  REQUIRE(win_id != kInvalidNodeId);

  auto t1 = engine.dispatch_press(press_nodes[0]);
  REQUIRE_MESSAGE(t1.js.ok, t1.js.error);

  CHECK(engine.core().node_plain_text(text_id) ==
        "/work/readme.md+/work/src/app.tsx|/work/project|/work/output.patch|cancelled|unsupported scheme");

  REQUIRE(open_file_calls.size() == 1);
  CHECK(open_file_calls[0].title == "Attach files");
  CHECK(open_file_calls[0].default_path == "/work");
  CHECK(open_file_calls[0].accept_label == "Attach");
  CHECK(open_file_calls[0].multiple == true);
  REQUIRE(open_file_calls[0].filters.size() == 1);
  CHECK(open_file_calls[0].filters[0].name == "Markdown");
  CHECK(open_file_calls[0].filters[0].extensions == std::vector<std::string>{"md"});
  CHECK(open_file_calls[0].filters[0].mime_types == std::vector<std::string>{"text/markdown"});

  REQUIRE(open_folder_calls.size() == 1);
  CHECK(open_folder_calls[0].title == "Pick Workspace");

  REQUIRE(save_file_calls.size() == 2);
  CHECK(save_file_calls[0].default_name == "changes.patch");

  REQUIRE(external_uris.size() == 2);
  CHECK(external_uris[0] == "https://example.com/docs");
  CHECK(external_uris[1] == "bad://fail");

  REQUIRE(notifications.size() == 2);
  CHECK(notifications[0].id == "agent-done");
  CHECK(notifications[0].title == "Build Complete");
  CHECK(notifications[0].body == "All checks passed");
  CHECK(notifications[0].icon == "emblem-ok-symbolic");
  CHECK(notifications[0].priority == NotificationPriority::High);
  CHECK(notifications[1].title == "Short Title");
  CHECK(notifications[1].body == "Short Body");
  CHECK(notifications[1].priority == NotificationPriority::Normal);

  REQUIRE(window_actions.size() == 7);
  CHECK(window_actions[0].action == WindowAction::Maximize);
  CHECK(window_actions[0].window_id.empty());
  CHECK(window_actions[1].action == WindowAction::Unmaximize);
  CHECK(window_actions[1].window_id == "main");
  CHECK(window_actions[2].action == WindowAction::Minimize);
  CHECK(window_actions[2].node_id == win_id);
  CHECK(window_actions[2].window_id == "main");
  CHECK(window_actions[3].action == WindowAction::Fullscreen);
  CHECK(window_actions[4].action == WindowAction::Unfullscreen);
  CHECK(window_actions[5].action == WindowAction::RequestAttention);
  CHECK(window_actions[5].window_id == "main");
  CHECK(window_actions[6].action == WindowAction::Close);
  CHECK(window_actions[6].window_id == "aux");

  // Cancellation path for openFileDialog -> null
  cancel_next_open = true;
  auto t2 = engine.dispatch_press(press_nodes[1]);
  REQUIRE_MESSAGE(t2.js.ok, t2.js.error);
  CHECK(engine.core().node_plain_text(text_id) == "open-cancelled");
}

TEST_CASE("DesktopServices dual-thread Engine: async completion, hot-reload fencing, and multi-Engine isolation") {
  std::mutex mu;
  std::condition_variable cv;
  std::function<void(DesktopPathsResult)> held_dialog_done;
  std::string observed_text_a;
  std::string observed_text_b;

  auto make_engine_cfg = [&](const std::string& tag,
                             bool defer_first_dialog,
                             std::string& out_text) {
    Engine::Config cfg;
    cfg.initial_viewport = Size{400.0f, 300.0f};
    cfg.desktop_services.open_file_dialog =
        [&, tag, defer_first_dialog](OpenFileDialogOptions,
                                     std::function<void(DesktopPathsResult)> done) {
          if (defer_first_dialog) {
            std::lock_guard lock(mu);
            if (!held_dialog_done) {
              held_dialog_done = std::move(done);
              cv.notify_all();
              return;
            }
          }
          done(DesktopPathsResult::ok_paths({"/iso/" + tag + ".txt"}));
        };
    cfg.on_mount = [&mu, &cv, &out_text](MountBatch batch) {
      std::lock_guard lock(mu);
      for (const auto& item : batch.items) {
        if (auto* tl = std::get_if<MountSetTextLayout>(&item)) {
          if (tl->layout) {
            out_text = tl->layout->content.plain_text();
            cv.notify_all();
          }
        }
      }
    };
    return cfg;
  };

  constexpr const char* kGen1 = R"js(
import { mount, signal } from "cppsh";
import { openFileDialog } from "cppsh/desktop";
import { element, insert } from "cppsh:rt";

const label = signal("waiting-gen1");
openFileDialog({ title: "Gen1" }).then((paths) => {
  label.set("gen1:" + (paths ? paths.join(",") : "null"));
});

mount(() => {
  const t = element("text");
  insert(t, () => label());
  return t;
});
)js";

  constexpr const char* kGen2 = R"js(
import { mount, signal } from "cppsh";
import { openFileDialog } from "cppsh/desktop";
import { element, insert } from "cppsh:rt";

const label = signal("waiting-gen2");
openFileDialog({ title: "Gen2" }).then((paths) => {
  label.set("gen2:" + (paths ? paths.join(",") : "null"));
});

mount(() => {
  const t = element("text");
  insert(t, () => label());
  return t;
});
)js";

  Engine eng_a(make_engine_cfg("alpha", true, observed_text_a));
  Engine eng_b(make_engine_cfg("beta", false, observed_text_b));

  eng_a.load_module(kGen1, "a.js");
  eng_b.load_module(kGen2, "b.js");

  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() {
      return held_dialog_done != nullptr && observed_text_b == "gen2:/iso/beta.txt";
    }));
  }

  // Hot-reload Engine A while its gen1 dialog is still pending
  eng_a.reload_module(kGen2, "a.js");
  {
    std::unique_lock lock(mu);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&]() {
      return observed_text_a == "gen2:/iso/alpha.txt";
    }));
  }

  // Now complete the stale gen1 dialog callback — must be dropped cleanly by generation fencing!
  std::function<void(DesktopPathsResult)> stale_cb;
  {
    std::lock_guard lock(mu);
    stale_cb = std::move(held_dialog_done);
  }
  stale_cb(DesktopPathsResult::ok_paths({"/stale/should-not-apply.txt"}));

  // Verify Engine A still has gen2 text and Engine B stayed isolated
  eng_a.stop();
  eng_b.stop();
  CHECK(observed_text_a == "gen2:/iso/alpha.txt");
  CHECK(observed_text_b == "gen2:/iso/beta.txt");
}

TEST_CASE("Clipboard image read/write via DesktopServices and per-Engine fallback") {
  std::optional<ClipboardImage> mock_img;
  std::string mock_text;

  DesktopServices svc;
  svc.clipboard_write_text = [&](std::string text, std::function<void(DesktopVoidResult)> done) {
    mock_text = std::move(text);
    done(DesktopVoidResult::success());
  };
  svc.clipboard_read_text = [&](std::function<void(DesktopStringResult)> done) {
    done(DesktopStringResult::ok_value(mock_text));
  };
  svc.clipboard_write_image = [&](ClipboardImage img, std::function<void(DesktopVoidResult)> done) {
    mock_img = std::move(img);
    done(DesktopVoidResult::success());
  };
  svc.clipboard_read_image = [&](std::function<void(DesktopImageResult)> done) {
    if (mock_img.has_value()) {
      done(DesktopImageResult::ok_image(*mock_img));
    } else {
      done(DesktopImageResult::empty());
    }
  };

  constexpr const char* kBundle = R"js(
import { mount, signal, Clipboard } from "cppsh";
import { element, prop, append, insert } from "cppsh:rt";

const out = signal("init");

async function testClipboard() {
  const emptyImg = await Clipboard.readImage();
  await Clipboard.writeText("hello-desktop");
  const txt = await Clipboard.readText();

  const pngHeader = new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  await Clipboard.writeImage(pngHeader);
  const read1 = await Clipboard.readImage();

  const ab = new Uint8Array([1, 2, 3, 4]).buffer;
  await Clipboard.writeImage({ data: ab, mimeType: "image/png", width: 2, height: 2 });
  const read2 = await Clipboard.readImage();

  out.set([
    emptyImg === null ? "empty-null" : "not-null",
    txt,
    read1 ? `${read1.mimeType}:${Array.from(read1.data).join(",")}` : "null",
    read2 ? `${read2.mimeType}:${read2.width}x${read2.height}:${Array.from(read2.data).join(",")}` : "null",
  ].join("|"));
}

mount(() => {
  const btn = element("view");
  prop(btn, "onPress", () => { void testClipboard(); });
  const t = element("text");
  insert(t, () => out());
  const root = element("view");
  append(root, btn);
  append(root, t);
  return root;
});
)js";

  HeadlessEngine::Options opts;
  opts.desktop_services = svc;
  HeadlessEngine engine(opts);
  auto init = engine.load_module(kBundle, "clipboard_img.js");
  REQUIRE_MESSAGE(init.js.ok, init.js.error);

  NodeId btn_id = kInvalidNodeId;
  NodeId text_id = kInvalidNodeId;
  for (const auto& item : init.batch.items) {
    if (auto* c = std::get_if<MountCreateView>(&item)) {
      if (c->kind == ViewKind::Text) text_id = c->id;
    }
    if (auto* m = std::get_if<MountSetEventMask>(&item)) {
      if (m->mask.has(EventMask::kPress)) btn_id = m->id;
    }
  }
  REQUIRE(btn_id != kInvalidNodeId);
  REQUIRE(text_id != kInvalidNodeId);

  auto turn = engine.dispatch_press(btn_id);
  REQUIRE_MESSAGE(turn.js.ok, turn.js.error);
  CHECK(engine.core().node_plain_text(text_id) ==
        "empty-null|hello-desktop|image/png:137,80,78,71,13,10,26,10|image/png:2x2:1,2,3,4");
  REQUIRE(mock_img.has_value());
  CHECK(mock_img->bytes == std::vector<uint8_t>({1, 2, 3, 4}));
  CHECK(mock_img->width == 2);
  CHECK(mock_img->height == 2);

  // Per-Engine fallback isolation (no DesktopServices injected)
  HeadlessEngine eng1;
  HeadlessEngine eng2;
  constexpr const char* kFallback = R"js(
import { mount, Clipboard } from "cppsh";
import { element } from "cppsh:rt";
Clipboard.writeImage(new Uint8Array([9, 8, 7]));
mount(() => element("view"));
)js";
  auto r1 = eng1.load_module(kFallback, "fb1.js");
  REQUIRE_MESSAGE(r1.js.ok, r1.js.error);
  REQUIRE(eng1.clipboard_image().has_value());
  CHECK(eng1.clipboard_image()->bytes == std::vector<uint8_t>({9, 8, 7}));
  CHECK_FALSE(eng2.clipboard_image().has_value());
}

TEST_CASE("Linux text/uri-list drop parser decodes file URIs, ignores comments, and preserves external URIs") {
  constexpr const char* kPayload =
      "# dragged files\r\n"
      "file:///tmp/hello%20world.png\r\n"
      "   \n"
      "https://example.com/issue/9\n"
      "file:///home/user/notes.md\r\n";

  FileDropEvent ev = linux_platform::parse_uri_list_drop(kPayload, 12.5f, 34.0f);
  CHECK(ev.x == doctest::Approx(12.5f));
  CHECK(ev.y == doctest::Approx(34.0f));
  CHECK(ev.paths == std::vector<std::string>{"/tmp/hello world.png", "/home/user/notes.md"});
  CHECK(ev.uris == std::vector<std::string>{
                       "file:///tmp/hello%20world.png",
                       "https://example.com/issue/9",
                       "file:///home/user/notes.md",
                   });
}
