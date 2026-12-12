#include "ade_host.hpp"

#include "proc_runner.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cppsh::ade {

namespace {

namespace fs = std::filesystem;
using NumStat = std::pair<std::optional<int64_t>, std::optional<int64_t>>;

constexpr auto kGitTimeout = std::chrono::seconds(10);
constexpr size_t kMaxGitOutputBytes = 4U * 1024U * 1024U;
// Well-known SHA-1 of git's empty tree, used when HEAD has no commits yet.
constexpr const char* kEmptyTreeSha = "4b825dc642cb6eb9a060e54bf8d69288fbee4904";

ProcessResult run_git(const std::vector<std::string>& args,
                      const std::string& cwd,
                      std::chrono::milliseconds timeout = kGitTimeout) {
  std::vector<std::string> argv;
  argv.reserve(args.size() + 19);
  argv.push_back("git");
  // Pin deterministic, machine-readable output regardless of the user's ~/.gitconfig.
  for (const char* cfg : {"core.pager=cat",
                          "color.ui=false",
                          "color.diff=false",
                          "color.status=false",
                          "core.quotepath=false",
                          "diff.mnemonicprefix=false",
                          "diff.noprefix=false",
                          "interactive.difffilter=",
                          "branch.sort=refname"}) {
    argv.push_back("-c");
    argv.push_back(cfg);
  }
  argv.insert(argv.end(), args.begin(), args.end());

  RunProcessOptions popts;
  popts.cwd = cwd.empty() ? "." : cwd;
  popts.timeout = timeout;
  popts.max_stdout_bytes = kMaxGitOutputBytes;
  popts.max_stderr_bytes = 512U * 1024U;
  popts.extra_env = {
      {"GIT_TERMINAL_PROMPT", "0"},
      {"GIT_PAGER", "cat"},
      {"PAGER", "cat"},
      {"GIT_EDITOR", "true"},
      {"GIT_SEQUENCE_EDITOR", "true"},
      {"LC_ALL", "C"},
  };
  return run_process(argv, popts);
}

[[noreturn]] void throw_git_error(std::string_view command, const ProcessResult& res) {
  std::string detail = trim_ascii(res.err);
  if (detail.empty()) detail = trim_ascii(res.out);
  if (detail.empty()) detail = "exit code " + std::to_string(res.exit_code);
  throw std::runtime_error("git " + std::string(command) + " failed: " + detail);
}

std::vector<std::string> split_lines(const std::string& text) {
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    std::string_view line = nl == std::string::npos
                                ? std::string_view(text).substr(pos)
                                : std::string_view(text).substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (!line.empty()) out.emplace_back(line);
    if (nl == std::string::npos) break;
    pos = nl + 1;
  }
  return out;
}

std::optional<int64_t> parse_numstat_count(std::string_view token) {
  if (token.empty() || token == "-") return std::nullopt;
  int64_t value = 0;
  auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), value);
  if (ec != std::errc{} || ptr != token.data() + token.size() || value < 0) {
    return std::nullopt;
  }
  return value;
}

std::map<std::string, NumStat> parse_numstat_z(const std::string& out) {
  std::map<std::string, NumStat> stats;
  size_t pos = 0;
  while (pos < out.size()) {
    size_t nul = out.find('\0', pos);
    if (nul == std::string::npos) break;
    std::string_view rec(out.data() + pos, nul - pos);
    pos = nul + 1;
    if (rec.empty()) continue;

    size_t t1 = rec.find('\t');
    if (t1 == std::string_view::npos) continue;
    size_t t2 = rec.find('\t', t1 + 1);
    if (t2 == std::string_view::npos) continue;

    auto adds = parse_numstat_count(rec.substr(0, t1));
    auto dels = parse_numstat_count(rec.substr(t1 + 1, t2 - t1 - 1));

    std::string path;
    if (t2 + 1 == rec.size()) {
      // Rename/copy record: "<add>\t<del>\t\0<old>\0<new>\0"
      size_t old_end = out.find('\0', pos);
      if (old_end == std::string::npos) break;
      pos = old_end + 1;
      size_t new_end = out.find('\0', pos);
      if (new_end == std::string::npos) break;
      path.assign(out.data() + pos, new_end - pos);
      pos = new_end + 1;
    } else {
      path.assign(rec.substr(t2 + 1));
    }
    if (path.empty()) continue;

    auto& slot = stats[path];
    if (adds.has_value()) {
      slot.first = slot.first.value_or(0) + *adds;
    }
    if (dels.has_value()) {
      slot.second = slot.second.value_or(0) + *dels;
    }
  }
  return stats;
}

void merge_numstat(const std::string& out, std::map<std::string, NumStat>& into) {
  auto part = parse_numstat_z(out);
  for (auto& [path, ns] : part) {
    auto& slot = into[path];
    if (ns.first.has_value()) slot.first = slot.first.value_or(0) + *ns.first;
    if (ns.second.has_value()) slot.second = slot.second.value_or(0) + *ns.second;
  }
}

std::optional<std::string> resolve_default_base_branch(const std::string& cwd,
                                                       const std::optional<std::string>& current) {
  auto origin_head = run_git({"symbolic-ref", "--quiet", "--short", "refs/remotes/origin/HEAD"}, cwd);
  if (origin_head.exit_code == 0) {
    std::string name = trim_ascii(origin_head.out);
    if (!name.empty() && (!current || name != *current)) return name;
  }
  for (const char* candidate : {"main", "master", "develop", "trunk"}) {
    auto check = run_git({"show-ref", "--verify", "--quiet",
                          std::string("refs/heads/") + candidate},
                         cwd);
    if (check.exit_code == 0 && (!current || *current != candidate)) {
      return std::string(candidate);
    }
  }
  return std::nullopt;
}

std::string resolve_worktree_path(const std::string& repo_cwd, const std::string& raw_path) {
  std::string expanded = expand_tilde(raw_path);
  fs::path p(expanded);
  if (!p.is_absolute()) {
    p = fs::path(repo_cwd) / p;
  }
  return p.lexically_normal().string();
}

const NativeValue::Object& require_object(std::span<const NativeValue> args,
                                          std::string_view fn_name) {
  if (args.empty() || !args[0].is_object()) {
    throw std::runtime_error(std::string(fn_name) + " expects an options object");
  }
  return args[0].as_object();
}

std::string obj_string(const NativeValue::Object& obj,
                       std::string_view key,
                       std::string fallback = {}) {
  auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->second.is_string()) return fallback;
  return it->second.as_string();
}

bool obj_bool(const NativeValue::Object& obj, std::string_view key, bool fallback = false) {
  auto it = obj.find(std::string(key));
  if (it == obj.end() || !it->second.is_bool()) return fallback;
  return it->second.as_bool();
}

std::string require_non_empty(const std::string& value, std::string_view field) {
  if (value.empty()) {
    throw std::runtime_error("Missing required string field '" + std::string(field) + "'");
  }
  return value;
}

void register_git_fns(NativeRegistry::ModuleBuilder mod, std::shared_ptr<HostWorkerPool> pool) {
  mod.async_fn("isRepo",
               [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                 std::string cwd = (args.empty() || !args[0].is_string())
                                       ? "."
                                       : args[0].as_string();
                 pool->enqueue([cwd = std::move(cwd), done = std::move(done)]() mutable {
                   try {
                     done(NativeAsyncResult::resolve(NativeValue(git_is_repo(cwd))));
                   } catch (const std::exception& e) {
                     done(NativeAsyncResult::reject(e.what()));
                   }
                 });
               })
      .async_fn("currentBranch",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  std::string cwd = (args.empty() || !args[0].is_string())
                                        ? "."
                                        : args[0].as_string();
                  pool->enqueue([cwd = std::move(cwd), done = std::move(done)]() mutable {
                    try {
                      auto branch = git_current_branch(cwd);
                      done(NativeAsyncResult::resolve(
                          branch ? NativeValue(std::move(*branch)) : NativeValue(nullptr)));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("listBranches",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  std::string cwd = (args.empty() || !args[0].is_string())
                                        ? "."
                                        : args[0].as_string();
                  pool->enqueue([cwd = std::move(cwd), done = std::move(done)]() mutable {
                    try {
                      NativeValue::Array out;
                      for (auto& b : git_list_branches(cwd)) out.emplace_back(std::move(b));
                      done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("status",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  std::string cwd = (args.empty() || !args[0].is_string())
                                        ? "."
                                        : args[0].as_string();
                  pool->enqueue([cwd = std::move(cwd), done = std::move(done)]() mutable {
                    try {
                      NativeValue::Array out;
                      for (const auto& e : git_status(cwd)) {
                        NativeValue::Object obj;
                        obj["path"] = e.path;
                        obj["indexStatus"] = e.index_status;
                        obj["workTreeStatus"] = e.work_tree_status;
                        if (!e.orig_path.empty()) obj["origPath"] = e.orig_path;
                        if (e.additions.has_value()) obj["additions"] = static_cast<double>(*e.additions);
                        if (e.deletions.has_value()) obj["deletions"] = static_cast<double>(*e.deletions);
                        out.emplace_back(std::move(obj));
                      }
                      done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("diff",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  try {
                    const auto& obj = require_object(args, "diff");
                    GitDiffOptions opts;
                    opts.cwd = obj_string(obj, "cwd", ".");
                    opts.mode = obj_string(obj, "mode", "uncommitted");
                    opts.base_branch = obj_string(obj, "baseBranch");
                    opts.path = obj_string(obj, "path");
                    pool->enqueue([opts = std::move(opts), done = std::move(done)]() mutable {
                      try {
                        done(NativeAsyncResult::resolve(NativeValue(git_diff(opts))));
                      } catch (const std::exception& e) {
                        done(NativeAsyncResult::reject(e.what()));
                      }
                    });
                  } catch (const std::exception& e) {
                    done(NativeAsyncResult::reject(e.what()));
                  }
                })
      .async_fn("lsFiles",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  std::string cwd = (args.empty() || !args[0].is_string())
                                        ? "."
                                        : args[0].as_string();
                  size_t limit = 0;
                  if (args.size() > 1 && args[1].is_number() && args[1].as_number() > 0) {
                    limit = static_cast<size_t>(args[1].as_number());
                  }
                  pool->enqueue([cwd = std::move(cwd), limit, done = std::move(done)]() mutable {
                    try {
                      NativeValue::Array out;
                      for (auto& f : git_ls_files(cwd, limit)) out.emplace_back(std::move(f));
                      done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("worktreeList",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  std::string cwd = (args.empty() || !args[0].is_string())
                                        ? "."
                                        : args[0].as_string();
                  pool->enqueue([cwd = std::move(cwd), done = std::move(done)]() mutable {
                    try {
                      NativeValue::Array out;
                      for (const auto& wt : git_worktree_list(cwd)) {
                        NativeValue::Object obj;
                        obj["path"] = wt.path;
                        obj["branch"] = wt.branch;
                        obj["head"] = wt.head;
                        out.emplace_back(std::move(obj));
                      }
                      done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                    } catch (const std::exception& e) {
                      done(NativeAsyncResult::reject(e.what()));
                    }
                  });
                })
      .async_fn("worktreeAdd",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  try {
                    const auto& obj = require_object(args, "worktreeAdd");
                    GitWorktreeAddOptions opts;
                    opts.repo_cwd = obj_string(obj, "repoCwd");
                    opts.worktree_path = obj_string(obj, "worktreePath");
                    opts.new_branch = obj_string(obj, "newBranch");
                    opts.base_ref = obj_string(obj, "baseRef");
                    pool->enqueue([opts = std::move(opts), done = std::move(done)]() mutable {
                      try {
                        auto wt = git_worktree_add(opts);
                        NativeValue::Object out;
                        out["path"] = wt.path;
                        out["branch"] = wt.branch;
                        done(NativeAsyncResult::resolve(NativeValue(std::move(out))));
                      } catch (const std::exception& e) {
                        done(NativeAsyncResult::reject(e.what()));
                      }
                    });
                  } catch (const std::exception& e) {
                    done(NativeAsyncResult::reject(e.what()));
                  }
                })
      .async_fn("worktreeRemove",
                [pool](std::span<const NativeValue> args, NativeAsyncCallback done) {
                  try {
                    const auto& obj = require_object(args, "worktreeRemove");
                    GitWorktreeRemoveOptions opts;
                    opts.repo_cwd = obj_string(obj, "repoCwd");
                    opts.worktree_path = obj_string(obj, "worktreePath");
                    opts.force = obj_bool(obj, "force", false);
                    pool->enqueue([opts = std::move(opts), done = std::move(done)]() mutable {
                      try {
                        git_worktree_remove(opts);
                        done(NativeAsyncResult::resolve(NativeValue(nullptr)));
                      } catch (const std::exception& e) {
                        done(NativeAsyncResult::reject(e.what()));
                      }
                    });
                  } catch (const std::exception& e) {
                    done(NativeAsyncResult::reject(e.what()));
                  }
                });
}

}  // namespace

bool git_is_repo(const std::string& cwd) {
  if (!cwd.empty()) {
    std::error_code ec;
    if (!fs::is_directory(fs::path(expand_tilde(cwd)), ec)) return false;
  }
  auto res = run_git({"rev-parse", "--is-inside-work-tree"}, cwd);
  return res.exit_code == 0 && trim_ascii(res.out) == "true";
}

std::optional<std::string> git_current_branch(const std::string& cwd) {
  auto res = run_git({"symbolic-ref", "--short", "-q", "HEAD"}, cwd);
  if (res.exit_code != 0) return std::nullopt;
  std::string branch = trim_ascii(res.out);
  if (branch.empty()) return std::nullopt;
  return branch;
}

std::vector<std::string> git_list_branches(const std::string& cwd) {
  auto res = run_git({"for-each-ref", "--format=%(refname:short)", "refs/heads"}, cwd);
  if (res.exit_code != 0) throw_git_error("for-each-ref", res);
  return split_lines(res.out);
}

std::vector<GitStatusEntry> git_status(const std::string& cwd) {
  auto status_res = run_git({"status", "--porcelain=v1", "--untracked-files=all", "-z"}, cwd);
  if (status_res.exit_code != 0) throw_git_error("status", status_res);

  std::vector<GitStatusEntry> entries;
  const std::string& out = status_res.out;
  size_t pos = 0;
  while (pos < out.size()) {
    size_t nul = out.find('\0', pos);
    if (nul == std::string::npos) break;
    std::string_view rec(out.data() + pos, nul - pos);
    pos = nul + 1;
    if (rec.size() < 3) continue;

    GitStatusEntry entry;
    entry.index_status.assign(1, rec[0]);
    entry.work_tree_status.assign(1, rec[1]);
    std::string first_path(rec.substr(3));
    if ((rec[0] == 'R' || rec[0] == 'C') && pos < out.size()) {
      // In -z mode porcelain v1 emits "XY <new>\0<old>\0".
      size_t old_end = out.find('\0', pos);
      if (old_end != std::string::npos) {
        entry.orig_path = std::move(first_path);
        entry.path.assign(out.data() + pos, old_end - pos);
        pos = old_end + 1;
      } else {
        entry.path = std::move(first_path);
      }
    } else {
      entry.path = std::move(first_path);
    }
    entries.push_back(std::move(entry));
  }

  std::map<std::string, NumStat> stats;
  auto staged = run_git({"diff", "--cached", "--numstat", "-z"}, cwd);
  if (staged.exit_code == 0) merge_numstat(staged.out, stats);
  auto unstaged = run_git({"diff", "--numstat", "-z"}, cwd);
  if (unstaged.exit_code == 0) merge_numstat(unstaged.out, stats);

  for (auto& entry : entries) {
    auto it = stats.find(entry.path);
    if (it != stats.end()) {
      entry.additions = it->second.first;
      entry.deletions = it->second.second;
    }
  }
  return entries;
}

std::string git_diff(const GitDiffOptions& opts) {
  const std::string cwd = opts.cwd.empty() ? "." : opts.cwd;
  std::vector<std::string> args = {
      "diff", "--no-color", "--no-ext-diff", "--src-prefix=a/", "--dst-prefix=b/"};
  const std::string path_suffix = opts.path;

  auto has_head = run_git({"rev-parse", "--verify", "--quiet", "HEAD"}, cwd);

  if (opts.mode == "branch") {
    auto current = git_current_branch(cwd);
    std::string base = opts.base_branch;
    if (base.empty()) {
      auto detected = resolve_default_base_branch(cwd, current);
      if (detected) base = *detected;
    }
    if (!base.empty()) {
      auto verify = run_git({"rev-parse", "--verify", "--quiet", base + "^{commit}"}, cwd);
      if (verify.exit_code == 0) {
        auto mb = run_git({"merge-base", base, "HEAD"}, cwd);
        std::string base_ref = trim_ascii(mb.out);
        if (mb.exit_code != 0 || base_ref.empty()) base_ref = base;
        args.push_back(base_ref);
        if (!path_suffix.empty()) {
          args.push_back("--");
          args.push_back(path_suffix);
        }
        auto res = run_git(args, cwd);
        if (res.exit_code != 0) throw_git_error("diff", res);
        return res.out;
      }
    }
  }

  args.push_back(has_head.exit_code == 0 ? "HEAD" : kEmptyTreeSha);
  if (!path_suffix.empty()) {
    args.push_back("--");
    args.push_back(path_suffix);
  }
  auto res = run_git(args, cwd);
  if (res.exit_code != 0) throw_git_error("diff", res);
  return res.out;
}

std::vector<std::string> git_ls_files(const std::string& cwd, size_t limit) {
  auto res = run_git({"ls-files", "--cached", "--others", "--exclude-standard", "-z"}, cwd);
  if (res.exit_code != 0) throw_git_error("ls-files", res);

  std::vector<std::string> files;
  std::unordered_set<std::string> seen;
  size_t pos = 0;
  while (pos < res.out.size()) {
    size_t nul = res.out.find('\0', pos);
    std::string_view item = nul == std::string::npos
                                ? std::string_view(res.out).substr(pos)
                                : std::string_view(res.out).substr(pos, nul - pos);
    if (!item.empty()) {
      std::string path(item);
      if (seen.insert(path).second) {
        files.push_back(std::move(path));
        if (limit > 0 && files.size() >= limit) break;
      }
    }
    if (nul == std::string::npos) break;
    pos = nul + 1;
  }
  std::sort(files.begin(), files.end());
  return files;
}

std::vector<GitWorktreeInfo> git_worktree_list(const std::string& cwd) {
  auto res = run_git({"worktree", "list", "--porcelain", "-z"}, cwd);
  if (res.exit_code != 0) {
    // Older git versions lack `-z` for `worktree list --porcelain`.
    res = run_git({"worktree", "list", "--porcelain"}, cwd);
  }
  if (res.exit_code != 0) throw_git_error("worktree list", res);

  const char delim = res.out.find('\0') != std::string::npos ? '\0' : '\n';
  std::vector<GitWorktreeInfo> out;
  GitWorktreeInfo cur;
  bool in_record = false;
  auto flush = [&]() {
    if (!in_record) return;
    if (!cur.path.empty()) out.push_back(std::move(cur));
    cur = GitWorktreeInfo{};
    in_record = false;
  };

  size_t pos = 0;
  while (pos <= res.out.size()) {
    size_t end = res.out.find(delim, pos);
    std::string_view line = end == std::string::npos
                                ? std::string_view(res.out).substr(pos)
                                : std::string_view(res.out).substr(pos, end - pos);
    if (delim == '\0' && end == std::string::npos) break;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) {
      flush();
    } else {
      in_record = true;
      if (line.starts_with("worktree ")) {
        cur.path = std::string(line.substr(9));
      } else if (line.starts_with("HEAD ")) {
        cur.head = std::string(line.substr(5));
      } else if (line.starts_with("branch ")) {
        std::string ref(line.substr(7));
        constexpr std::string_view kHeads = "refs/heads/";
        if (ref.starts_with(kHeads)) ref.erase(0, kHeads.size());
        cur.branch = std::move(ref);
      }
    }
    if (end == std::string::npos) break;
    pos = end + 1;
  }
  flush();
  return out;
}

GitWorktreeInfo git_worktree_add(const GitWorktreeAddOptions& opts) {
  require_non_empty(opts.repo_cwd, "repoCwd");
  require_non_empty(opts.worktree_path, "worktreePath");
  require_non_empty(opts.new_branch, "newBranch");

  std::string wt_path = resolve_worktree_path(opts.repo_cwd, opts.worktree_path);
  std::vector<std::string> args = {"worktree", "add", "-b", opts.new_branch, wt_path};
  if (!opts.base_ref.empty()) args.push_back(opts.base_ref);

  auto res = run_git(args, opts.repo_cwd);
  if (res.exit_code != 0) throw_git_error("worktree add", res);
  return GitWorktreeInfo{std::move(wt_path), opts.new_branch, {}};
}

void git_worktree_remove(const GitWorktreeRemoveOptions& opts) {
  require_non_empty(opts.repo_cwd, "repoCwd");
  require_non_empty(opts.worktree_path, "worktreePath");

  std::string wt_path = resolve_worktree_path(opts.repo_cwd, opts.worktree_path);
  std::vector<std::string> args = {"worktree", "remove"};
  if (opts.force) args.push_back("--force");
  args.push_back(wt_path);

  auto res = run_git(args, opts.repo_cwd);
  if (res.exit_code != 0) throw_git_error("worktree remove", res);
}

void register_host_git(NativeRegistry& registry, HostOptions options) {
  auto pool = options.worker_pool ? std::move(options.worker_pool)
                                  : std::make_shared<HostWorkerPool>(4);
  register_host_git(registry, std::move(pool));
}

void register_host_git(NativeRegistry& registry, std::shared_ptr<HostWorkerPool> pool) {
  if (!pool) pool = std::make_shared<HostWorkerPool>(4);
  register_git_fns(registry.module("host/git"), std::move(pool));
}

}  // namespace cppsh::ade
