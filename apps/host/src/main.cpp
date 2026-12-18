#include "cppsh/engine/bundle.hpp"
#include "cppsh/engine/engine.hpp"
#include "cppsh/engine/test_runner.hpp"
#include "cppsh/platform/linux/linux_app.hpp"
#include "cppsh/platform/linux/pango_text.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>

namespace {

std::optional<std::string> read_file(const std::string& path) {
  std::ifstream ifs(path, std::ios::in | std::ios::binary);
  if (!ifs) return std::nullopt;
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

void print_usage(const char* argv0) {
  std::fprintf(stderr,
               "Usage: %s [<bundle.js|app.qjsb>] [--width N] [--height N] [--title STR] [--watch] "
               "[--inspect] [--dump-tree] [--trace] [--emit-bytecode <out.qjsb>] [--exit-after-ms N]\n"
               "       %s test <test.js|test.qjsb> [--width N] [--height N] [--real-text] [--trace] [--json]\n",
               argv0, argv0);
}

int run_tests(int argc, char** argv) {
  std::string file_path;
  int width = 480;
  int height = 680;
  bool real_text = false;
  bool trace = false;
  bool json_out = false;

  for (int i = 2; i < argc; ++i) {
    std::string_view arg = argv[i];
    if (arg == "--real-text") {
      real_text = true;
    } else if (arg == "--trace") {
      trace = true;
    } else if (arg == "--json") {
      json_out = true;
    } else if (arg == "--width" && i + 1 < argc) {
      width = std::atoi(argv[++i]);
    } else if (arg == "--height" && i + 1 < argc) {
      height = std::atoi(argv[++i]);
    } else if (!arg.starts_with("-") && file_path.empty()) {
      file_path = std::string(arg);
    } else {
      std::fprintf(stderr, "Unknown test argument: %s\n", argv[i]);
      return 1;
    }
  }

  if (file_path.empty()) {
    std::fprintf(stderr, "cppsh-host test: missing test bundle path\n");
    return 1;
  }

  auto source = read_file(file_path);
  if (!source.has_value()) {
    std::fprintf(stderr, "[cppsh test] failed to read file: %s\n", file_path.c_str());
    return 1;
  }

  cppsh::HeadlessTestOptions opts;
  opts.viewport = cppsh::Size{static_cast<float>(width), static_cast<float>(height)};
  if (real_text) {
    opts.text_engine = std::make_shared<cppsh::linux_platform::PangoTextEngine>();
  }
  auto report = cppsh::run_headless_tests(*source, file_path, std::move(opts));
  if (!report.load_ok) {
    std::fprintf(stderr, "[cppsh test] load error: %s\n", report.load_error.c_str());
    return 1;
  }

  cppsh::print_test_report("cppsh test", report, json_out, trace);
  return report.summary.failed == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "test") {
    return run_tests(argc, argv);
  }

  std::string file_path;
  std::string emit_bc_path;
  int width = 0;
  int height = 0;
  std::string title;
  bool trace_mode = false;
  bool watch_mode = false;
  bool inspect_mode = false;
  bool dump_tree = false;
  int exit_after_ms = 0;

  for (int i = 1; i < argc; ++i) {
    std::string_view arg = argv[i];
    if (arg == "--trace") {
      trace_mode = true;
    } else if (arg == "--watch") {
      watch_mode = true;
    } else if (arg == "--inspect") {
      inspect_mode = true;
    } else if (arg == "--dump-tree") {
      dump_tree = true;
    } else if (arg == "--emit-bytecode" && i + 1 < argc) {
      emit_bc_path = argv[++i];
    } else if (arg == "--width" && i + 1 < argc) {
      width = std::atoi(argv[++i]);
    } else if (arg == "--height" && i + 1 < argc) {
      height = std::atoi(argv[++i]);
    } else if (arg == "--title" && i + 1 < argc) {
      title = argv[++i];
    } else if (arg == "--exit-after-ms" && i + 1 < argc) {
      exit_after_ms = std::atoi(argv[++i]);
    } else if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      return 0;
    } else if (!arg.starts_with("-") && file_path.empty()) {
      file_path = std::string(arg);
    } else {
      std::fprintf(stderr, "Unknown argument: %s\n", argv[i]);
      print_usage(argv[0]);
      return 1;
    }
  }

  // Standalone packaged app: no module path given -> load Bundle appended to this ELF.
  if (file_path.empty()) {
    auto embedded = cppsh::Bundle::from_self_executable();
    if (embedded.has_value()) {
      auto bc = embedded->entry_bytes(embedded->manifest().entry);
      if (!bc.has_value()) {
        std::fprintf(stderr, "[cppsh] Bundle entry '%s' not found\n",
                     embedded->manifest().entry.c_str());
        return 1;
      }
      if (title.empty()) title = embedded->manifest().title;
      if (width <= 0) width = embedded->manifest().width;
      if (height <= 0) height = embedded->manifest().height;
      if (width <= 0) width = 480;
      if (height <= 0) height = 680;
      cppsh::linux_platform::LinuxAppOptions opts;
      opts.title = std::move(title);
      opts.width = width;
      opts.height = height;
      opts.bundle = std::make_shared<cppsh::Bundle>(std::move(*embedded));
      opts.module_source.assign(reinterpret_cast<const char*>(bc->data()), bc->size());
      opts.module_filename = "asset://" + opts.bundle->manifest().entry;
      opts.exit_after_ms = exit_after_ms;
      opts.devtools_enabled = inspect_mode;
      return cppsh::linux_platform::run_linux_app(opts);
    }
    print_usage(argv[0]);
    return 1;
  }

  if (title.empty()) title = "cppsh";
  if (width <= 0) width = 480;
  if (height <= 0) height = 680;

  auto source = read_file(file_path);
  if (!source.has_value()) {
    std::fprintf(stderr, "Failed to read file: %s\n", file_path.c_str());
    return 1;
  }

  if (!emit_bc_path.empty()) {
    auto bc = cppsh::JsRuntime::compile_bytecode(*source, file_path);
    if (!bc.ok) {
      std::fprintf(stderr, "[cppsh] bytecode compile error: %s\n", bc.error.c_str());
      return 1;
    }
    std::ofstream ofs(emit_bc_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
      std::fprintf(stderr, "[cppsh] failed to write bytecode file: %s\n", emit_bc_path.c_str());
      return 1;
    }
    ofs.write(reinterpret_cast<const char*>(bc.bytes.data()),
              static_cast<std::streamsize>(bc.bytes.size()));
    std::printf("[cppsh] emitted bytecode: %s (%zu bytes)\n", emit_bc_path.c_str(), bc.bytes.size());
    return 0;
  }

  if (dump_tree) {
    cppsh::HeadlessEngine engine(
        nullptr, cppsh::Size{static_cast<float>(width), static_cast<float>(height)});
    auto res = engine.load_module(*source, file_path);
    if (!res.js.ok) {
      std::fprintf(stderr, "[dump-tree] JS error: %s\n", res.js.error.c_str());
      return 1;
    }
    auto snap = engine.inspect_tree();
    if (!snap) return 1;
    std::printf("%s\n", snap->to_json().c_str());
    return 0;
  }

  if (trace_mode) {
    auto t0 = std::chrono::steady_clock::now();
    auto pango = std::make_shared<cppsh::linux_platform::PangoTextEngine>();
    cppsh::HeadlessEngine engine(
        pango, cppsh::Size{static_cast<float>(width), static_cast<float>(height)});
    auto res = engine.load_module(*source, file_path);
    auto t1 = std::chrono::steady_clock::now();

    if (!res.js.ok) {
      std::fprintf(stderr, "[trace] JS error: %s\n", res.js.error.c_str());
      return 1;
    }

    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("[trace] initial mount: %.2f ms, %zu mount items, %u allocated nodes\n",
                ms,
                res.batch.items.size(),
                engine.js().allocated_node_count());

    size_t create_cnt = 0, frame_cnt = 0, style_cnt = 0, text_cnt = 0, mask_cnt = 0, ins_cnt = 0;
    for (const auto& item : res.batch.items) {
      if (std::holds_alternative<cppsh::MountCreateView>(item)) ++create_cnt;
      else if (std::holds_alternative<cppsh::MountSetFrame>(item)) ++frame_cnt;
      else if (std::holds_alternative<cppsh::MountSetViewStyle>(item)) ++style_cnt;
      else if (std::holds_alternative<cppsh::MountSetTextLayout>(item)) ++text_cnt;
      else if (std::holds_alternative<cppsh::MountSetEventMask>(item)) ++mask_cnt;
      else if (std::holds_alternative<cppsh::MountInsertView>(item)) ++ins_cnt;
    }
    std::printf(
        "[trace] breakdown: create=%zu insert=%zu frame=%zu style=%zu text=%zu event_mask=%zu\n",
        create_cnt,
        ins_cnt,
        frame_cnt,
        style_cnt,
        text_cnt,
        mask_cnt);
    return 0;
  }

  cppsh::linux_platform::LinuxAppOptions opts;
  opts.title = title;
  opts.width = width;
  opts.height = height;
  opts.module_source = std::move(*source);
  opts.module_filename = file_path;
  if (watch_mode) {
    opts.watch_path = file_path;
  }
  opts.exit_after_ms = exit_after_ms;
  opts.devtools_enabled = inspect_mode;
  return cppsh::linux_platform::run_linux_app(opts);
}
