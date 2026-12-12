#include "ade_host.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/platform/linux/pango_text.hpp"
#include "proc_runner.hpp"

#include <doctest/doctest.h>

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
using namespace std::chrono_literals;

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

struct TempTree {
  fs::path root;
  TempTree() {
    root = fs::temp_directory_path() /
           ("cppsh_ade_host_test_" + std::to_string(::getpid()) + "_" +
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

void write_file(const fs::path& p, std::string_view content) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string read_file(const fs::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

ade::ProcessResult git_cmd(const fs::path& cwd, std::vector<std::string> args) {
  std::vector<std::string> argv{"git", "-c", "user.email=ade@test.local", "-c", "user.name=ADE Test"};
  for (auto& a : args) argv.push_back(std::move(a));
  ade::RunProcessOptions opts;
  opts.cwd = cwd.string();
  return ade::run_process(argv, opts);
}

void init_git_repo(const fs::path& repo) {
  fs::create_directories(repo);
  auto init = git_cmd(repo, {"init", "-b", "main", "."});
  REQUIRE(init.exit_code == 0);
  write_file(repo / "README.md", "hello ade\n");
  write_file(repo / "src" / "main.ts", "const x = 1;\n");
  write_file(repo / ".gitignore", "ignored.log\n");
  REQUIRE(git_cmd(repo, {"add", "."}).exit_code == 0);
  REQUIRE(git_cmd(repo, {"commit", "-m", "initial"}).exit_code == 0);
}

std::string replace_all(std::string src, std::string_view needle, std::string_view repl) {
  size_t pos = 0;
  while ((pos = src.find(needle, pos)) != std::string::npos) {
    src.replace(pos, needle.size(), repl);
    pos += repl.size();
  }
  return src;
}

}  // namespace

TEST_CASE("host/git: real git repo status, diff, ls-files, branches, worktrees & argv safety") {
  TempTree tmp;
  const fs::path repo = tmp.root / "repo";
  const fs::path plain = tmp.root / "plain";
  fs::create_directories(plain);
  init_git_repo(repo);

  CHECK(ade::git_is_repo(repo.string()) == true);
  CHECK(ade::git_is_repo(plain.string()) == false);
  CHECK(ade::git_is_repo((tmp.root / "missing").string()) == false);

  auto branch = ade::git_current_branch(repo.string());
  REQUIRE(branch.has_value());
  CHECK(*branch == "main");
  CHECK_FALSE(ade::git_current_branch(plain.string()).has_value());

  REQUIRE(git_cmd(repo, {"checkout", "-b", "feature-x"}).exit_code == 0);
  auto branches = ade::git_list_branches(repo.string());
  CHECK(std::find(branches.begin(), branches.end(), "main") != branches.end());
  CHECK(std::find(branches.begin(), branches.end(), "feature-x") != branches.end());

  // Staged + unstaged modifications on the same file.
  write_file(repo / "src" / "main.ts", "const x = 1;\nconst staged = 2;\n");
  REQUIRE(git_cmd(repo, {"add", "src/main.ts"}).exit_code == 0);
  write_file(repo / "src" / "main.ts", "const x = 1;\nconst staged = 2;\nconst unstaged = 3;\n");
  write_file(repo / "notes" / "todo.txt", "untracked note\n");
  write_file(repo / "ignored.log", "ignore me\n");

  auto entries = ade::git_status(repo.string());
  std::map<std::string, ade::GitStatusEntry> by_path;
  for (auto& e : entries) by_path[e.path] = std::move(e);
  REQUIRE(by_path.contains("src/main.ts"));
  CHECK(by_path["src/main.ts"].index_status == "M");
  CHECK(by_path["src/main.ts"].work_tree_status == "M");
  CHECK(by_path["src/main.ts"].additions.value_or(0) >= 2);
  REQUIRE(by_path.contains("notes/todo.txt"));
  CHECK(by_path["notes/todo.txt"].index_status == "?");
  CHECK(by_path["notes/todo.txt"].work_tree_status == "?");
  CHECK_FALSE(by_path.contains("ignored.log"));

  ade::GitDiffOptions diff_opts;
  diff_opts.cwd = repo.string();
  diff_opts.mode = "uncommitted";
  const std::string uncommitted = ade::git_diff(diff_opts);
  CHECK(uncommitted.find("diff --git a/src/main.ts b/src/main.ts") != std::string::npos);
  CHECK(uncommitted.find("+const staged = 2;") != std::string::npos);
  CHECK(uncommitted.find("+const unstaged = 3;") != std::string::npos);

  diff_opts.path = "README.md";
  CHECK(ade::git_diff(diff_opts).empty());
  diff_opts.path = "src/main.ts";
  CHECK(ade::git_diff(diff_opts).find("+const unstaged = 3;") != std::string::npos);

  // Branch mode includes commits since merge-base plus uncommitted working-tree edits.
  REQUIRE(git_cmd(repo, {"add", "src/main.ts"}).exit_code == 0);
  REQUIRE(git_cmd(repo, {"commit", "-m", "feature work"}).exit_code == 0);
  write_file(repo / "README.md", "hello ade\nbranch-uncommitted-readme\n");
  ade::GitDiffOptions branch_opts;
  branch_opts.cwd = repo.string();
  branch_opts.mode = "branch";
  branch_opts.base_branch = "main";
  const std::string branch_diff = ade::git_diff(branch_opts);
  CHECK(branch_diff.find("+const staged = 2;") != std::string::npos);
  CHECK(branch_diff.find("+branch-uncommitted-readme") != std::string::npos);

  auto files = ade::git_ls_files(repo.string());
  CHECK(std::find(files.begin(), files.end(), "README.md") != files.end());
  CHECK(std::find(files.begin(), files.end(), "src/main.ts") != files.end());
  CHECK(std::find(files.begin(), files.end(), "notes/todo.txt") != files.end());
  CHECK(std::find(files.begin(), files.end(), "ignored.log") == files.end());
  CHECK(ade::git_ls_files(repo.string(), 1).size() == 1);

  // Worktree add / list / remove lifecycle.
  const fs::path wt_path = tmp.root / "worktrees" / "wt-1";
  ade::GitWorktreeAddOptions add_opts;
  add_opts.repo_cwd = repo.string();
  add_opts.worktree_path = wt_path.string();
  add_opts.new_branch = "ade/wt-1";
  add_opts.base_ref = "main";
  auto wt = ade::git_worktree_add(add_opts);
  CHECK(wt.branch == "ade/wt-1");
  CHECK(fs::is_regular_file(wt_path / "README.md"));

  auto wts = ade::git_worktree_list(repo.string());
  REQUIRE(wts.size() == 2);
  bool found_wt = false;
  for (const auto& w : wts) {
    if (fs::path(w.path).lexically_normal() == wt_path.lexically_normal()) {
      found_wt = true;
      CHECK(w.branch == "ade/wt-1");
      CHECK(w.head.size() == 40);
    }
  }
  CHECK(found_wt);

  // Dirty worktree refuses non-force removal and succeeds with force=true.
  write_file(wt_path / "scratch.txt", "dirty\n");
  ade::GitWorktreeRemoveOptions rm_opts;
  rm_opts.repo_cwd = repo.string();
  rm_opts.worktree_path = wt_path.string();
  rm_opts.force = false;
  CHECK_THROWS(ade::git_worktree_remove(rm_opts));
  rm_opts.force = true;
  ade::git_worktree_remove(rm_opts);
  CHECK_FALSE(fs::exists(wt_path));
  CHECK(ade::git_worktree_list(repo.string()).size() == 1);

  // Detached HEAD yields nullopt branch.
  auto head_sha = ade::trim_ascii(git_cmd(repo, {"rev-parse", "HEAD"}).out);
  REQUIRE(git_cmd(repo, {"checkout", "--detach", head_sha}).exit_code == 0);
  CHECK_FALSE(ade::git_current_branch(repo.string()).has_value());

  // Shell metacharacters in filenames must never be evaluated by a shell.
  const fs::path pwn_marker = tmp.root / "PWNED";
  const std::string evil_name = "evil-$(touch " + pwn_marker.string() + ").txt";
  write_file(repo / evil_name, "not executed\n");
  auto evil_files = ade::git_ls_files(repo.string());
  CHECK(std::find(evil_files.begin(), evil_files.end(), evil_name) != evil_files.end());
  auto evil_status = ade::git_status(repo.string());
  bool saw_evil = false;
  for (const auto& e : evil_status) {
    if (e.path == evil_name) saw_evil = true;
  }
  CHECK(saw_evil);
  CHECK_FALSE(fs::exists(pwn_marker));

  // Bounded subprocess runner enforces timeout and reaps the child (zero zombies).
  ade::RunProcessOptions fast_timeout;
  fast_timeout.timeout = 80ms;
  auto t0 = std::chrono::steady_clock::now();
  CHECK_THROWS_WITH(ade::run_process({"sleep", "10"}, fast_timeout),
                    doctest::Contains("timed out"));
  CHECK(std::chrono::steady_clock::now() - t0 < 2s);
  int status = 0;
  errno = 0;
  CHECK(::waitpid(-1, &status, WNOHANG) == -1);
  CHECK(errno == ECHILD);
}

TEST_CASE("proc_runner: shell-free command splitting and argv execution") {
  auto tokens = ade::split_command_line("code --new-window \"--profile=My Profile\" 'a b' c\\ d");
  REQUIRE(tokens.size() == 5);
  CHECK(tokens[0] == "code");
  CHECK(tokens[1] == "--new-window");
  CHECK(tokens[2] == "--profile=My Profile");
  CHECK(tokens[3] == "a b");
  CHECK(tokens[4] == "c d");

  TempTree tmp;
  ade::RunProcessOptions popts;
  popts.cwd = tmp.root.string();
  auto res = ade::run_process(
      {"printf", "%s|%s", "$(touch /tmp/should-not-exist-cppsh)", "ok"}, popts);
  CHECK(res.exit_code == 0);
  CHECK(res.out == "$(touch /tmp/should-not-exist-cppsh)|ok");
}

TEST_CASE("host/fs + host/git: dual-thread Engine JS bridge, inotify watchPikeConfig, and openInEditor") {
  TempTree tmp;
  const fs::path repo = tmp.root / "repo";
  init_git_repo(repo);
  write_file(repo / "notes.txt", "hello ade");
  write_file(tmp.root / "outside.txt", "secret");
  const char png_bytes[4] = {1, 2, 3, 4};
  {
    std::ofstream img(tmp.root / "pixel.png", std::ios::binary);
    img.write(png_bytes, 4);
  }

  // Fake editors record their argv so we can verify editor-specific line conventions.
  const fs::path bin_dir = tmp.root / "bin";
  const fs::path code_log = tmp.root / "code-args.txt";
  const fs::path nvim_log = tmp.root / "nvim-args.txt";
  write_file(bin_dir / "code", "#!/bin/sh\nprintf '%s\\n' \"$@\" > " + code_log.string() + "\n");
  write_file(bin_dir / "nvim", "#!/bin/sh\nprintf '%s\\n' \"$@\" > " + nvim_log.string() + "\n");
  fs::permissions(bin_dir / "code", fs::perms::owner_all);
  fs::permissions(bin_dir / "nvim", fs::perms::owner_all);

  ScopedEnv path_env("PATH", bin_dir.string() + ":" + ade::non_empty_env("PATH"));
  ScopedEnv cfg_env("PIKE_CONFIG_DIR", (tmp.root / "pike-cfg").string());
  ScopedEnv data_env("PIKE_DATA_DIR", (tmp.root / "pike-data").string());
  ScopedEnv state_env("PIKE_STATE_DIR", (tmp.root / "pike-state").string());
  ScopedEnv agent_env("PIKE_AGENT_DIR", "");
  ScopedEnv visual_env("VISUAL", "");
  ScopedEnv editor_env("EDITOR", "");

  auto pool = std::make_shared<ade::HostWorkerPool>(4);
  auto registry = std::make_shared<NativeRegistry>();
  ade::HostOptions opts;
  opts.worker_pool = pool;
  auto pike_host = std::make_shared<ade::PikeHost>(opts);
  auto fs_host = std::make_shared<ade::FsHost>(opts);
  ade::register_host_pike(*registry, pike_host);
  ade::register_host_git(*registry, pool);
  ade::register_host_fs(*registry, fs_host);

  std::string js = R"js(
import { mount, signal } from "cppsh";
import { element, insert } from "cppsh:rt";
import { on as onFs, readFileText, readFileBase64, writeExportFile, watchPikeConfig, openInEditor, hostPaths } from "host/fs";
import { isRepo, currentBranch, listBranches, status, diff, lsFiles, worktreeAdd, worktreeList, worktreeRemove } from "host/git";

const out = signal("starting");
let configEvents = 0;
onFs("pike_config_changed", () => {
  configEvents += 1;
  out.set("CONFIG_CHANGED:" + configEvents);
});

async function run() {
  await watchPikeConfig();
  const repoYes = await isRepo("__REPO__");
  const repoNo = await isRepo("__TMP__/plain");
  const branch = await currentBranch("__REPO__");
  const branches = await listBranches("__REPO__");
  const stEntries = await status("__REPO__");
  const diffText = await diff({ cwd: "__REPO__", mode: "uncommitted" });
  const files = await lsFiles("__REPO__");
  const wt = await worktreeAdd({ repoCwd: "__REPO__", worktreePath: "__TMP__/js-wt", newBranch: "js-wt" });
  const wts = await worktreeList("__REPO__");
  await worktreeRemove({ repoCwd: "__REPO__", worktreePath: wt.path, force: true });
  const wtsAfter = await worktreeList("__REPO__");

  const full = await readFileText({ root: "__REPO__", path: "notes.txt" });
  const trunc = await readFileText({ root: "__REPO__", path: "notes.txt", maxBytes: 5 });
  let traversalErr = "";
  try {
    await readFileText({ root: "__REPO__", path: "../outside.txt" });
  } catch (e) {
    traversalErr = e.message;
  }
  const b64 = await readFileBase64({ path: "__TMP__/pixel.png" });
  await writeExportFile("__TMP__/export/out.txt", "exported-ok");
  const paths = await hostPaths();

  await openInEditor({ path: "__REPO__/src/main.ts", line: 42, editorCmd: "code --new-window" });
  await openInEditor({ path: "__REPO__/README.md", line: 7, editorCmd: "nvim" });
  let missingEditorErr = "";
  try {
    await openInEditor({ path: "__REPO__/README.md", editorCmd: "missing-editor-cppsh-xyz" });
  } catch (e) {
    missingEditorErr = e.message;
  }

  out.set([
    repoYes && !repoNo ? "repo-ok" : "repo-bad",
    branch,
    branches.join(","),
    stEntries.some((e) => e.path === "notes.txt" && e.indexStatus === "?") ? "status-ok" : "status-bad",
    diffText.length === 0 ? "diff-clean" : "diff-dirty",
    files.includes("src/main.ts") ? "files-ok" : "files-bad",
    wts.length === 2 && wtsAfter.length === 1 ? "wt-ok" : "wt-bad",
    `${full.content}:${full.truncated}:${full.sizeBytes}`,
    `${trunc.content}:${trunc.truncated}:${trunc.sizeBytes}`,
    traversalErr,
    `${b64.base64}:${b64.mimeType}:${b64.sizeBytes}`,
    missingEditorErr.length > 0 ? "editor-err-ok" : "editor-err-bad",
    paths.worktreesDir.endsWith("/cppsh-ade/worktrees") ? "paths-ok" : "paths-bad",
  ].join("|"));
}

globalThis.__eventCount = () => configEvents;
run().catch((e) => out.set("ERROR:" + e.message));

mount(() => {
  const t = element("text");
  insert(t, () => out());
  return t;
});
)js";
  const std::string tmp_str = tmp.root.string();
  js = replace_all(std::move(js), "__REPO__", (tmp.root / "repo").string());
  js = replace_all(std::move(js), "__TMP__", tmp_str);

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
    engine.load_module(js, "ade_host_e2e.js");

    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, 15s, [&]() {
        return latest_text.starts_with("repo-ok|") || latest_text.starts_with("ERROR:") ||
               !errors.empty();
      }));
      for (const auto& e : errors) MESSAGE("JS ERROR: ", e);
      CHECK(errors.empty());
      const std::string expected =
          "repo-ok|main|main|status-ok|diff-clean|files-ok|wt-ok|"
          "hello ade:false:9|hello:true:9|path escapes workspace root|AQIDBA==:image/png:4|"
          "editor-err-ok|paths-ok";
      CHECK_MESSAGE(latest_text == expected, latest_text);
    }

    // Verify detached fake editors received the editor-specific line arguments.
    std::string code_args;
    std::string nvim_args;
    for (int i = 0; i < 100; ++i) {
      code_args = read_file(code_log);
      nvim_args = read_file(nvim_log);
      if (!code_args.empty() && !nvim_args.empty()) break;
      std::this_thread::sleep_for(20ms);
    }
    CHECK(code_args.find("--new-window\n-g\n" + (repo / "src" / "main.ts").string() + ":42\n") !=
          std::string::npos);
    CHECK(nvim_args.find("+7\n" + (repo / "README.md").string() + "\n") != std::string::npos);

    // inotify watch: creating the previously non-existent PIKE_CONFIG_DIR and updating
    // watched config files must emit "pike_config_changed" through the Engine bridge.
    write_file(tmp.root / "pike-cfg" / "config.json", "{\"default_model\":\"mock/mock\"}\n");
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, 5s, [&]() { return latest_text.starts_with("CONFIG_CHANGED:"); }));
      CHECK(latest_text == "CONFIG_CHANGED:1");
    }

    write_file(tmp.root / "pike-cfg" / "trust.json", "{\"trusted\":[]}\n");
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, 5s, [&]() { return latest_text == "CONFIG_CHANGED:2"; }));
    }
    write_file(tmp.root / "pike-data" / "model-catalog-cache.json", "{\"models\":[]}\n");
    {
      std::unique_lock lock(mu);
      REQUIRE(cv.wait_for(lock, 5s, [&]() { return latest_text == "CONFIG_CHANGED:3"; }));
    }

    // Unrelated files in the same directory must not trigger config-changed events.
    write_file(tmp.root / "pike-cfg" / "unrelated.txt", "ignore\n");
    std::this_thread::sleep_for(300ms);
    {
      std::lock_guard lock(mu);
      CHECK(latest_text == "CONFIG_CHANGED:3");
      CHECK(errors.empty());
    }

    fs_host->set_engine(nullptr);
    fs_host->shutdown();
    pike_host->set_engine(nullptr);
    engine.stop();
  }
  pike_host->shutdown();
  pool->shutdown();

  CHECK(read_file(tmp.root / "export" / "out.txt") == "exported-ok");
  int status = 0;
  errno = 0;
  CHECK(::waitpid(-1, &status, WNOHANG) == -1);
  CHECK(errno == ECHILD);

  const auto st = std::get<NativeValue::Object>(ade::make_daemon_status(opts).data);
  CHECK(st.at("running").as_bool() == false);
  CHECK(st.at("managed").as_bool() == true);
}
