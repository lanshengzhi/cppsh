#include "cppsh/engine/test_runner.hpp"

#include <chrono>
#include <cstdio>

namespace cppsh {

HeadlessTestReport run_headless_tests(std::string_view source, std::string_view filename,
                                      HeadlessTestOptions options) {
  HeadlessTestReport report;
  HeadlessEngine::Options eng_opts;
  eng_opts.initial_viewport = options.viewport;
  eng_opts.text_engine = std::move(options.text_engine);
  eng_opts.registry = std::move(options.registry);

  HeadlessEngine engine(std::move(eng_opts));
  engine.js().set_test_mode(true);
  engine.js().set_log_sink([](std::string_view level, std::string_view message) {
    std::fprintf(stderr, "[%.*s] %.*s\n", static_cast<int>(level.size()), level.data(),
                 static_cast<int>(message.size()), message.data());
  });

  auto t0 = std::chrono::steady_clock::now();
  auto load = engine.load_module(source, filename);
  auto t1 = std::chrono::steady_clock::now();
  report.load_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  report.initial_mount_items = load.batch.items.size();
  report.allocated_nodes = engine.js().allocated_node_count();

  if (!load.js.ok) {
    report.load_ok = false;
    report.load_error = std::move(load.js.error);
    return report;
  }

  report.summary = engine.run_tests();
  return report;
}

void print_test_report(std::string_view tag, const HeadlessTestReport& report, bool json_out,
                       bool trace) {
  std::string label = "[" + std::string(tag) + "]";
  if (trace) {
    std::fprintf(stderr, "%s load: %.2f ms, %zu mount items, %zu allocated nodes\n", label.c_str(),
                 report.load_ms, report.initial_mount_items, report.allocated_nodes);
  }
  const auto& summary = report.summary;
  if (json_out) {
    std::printf("%s\n", summary.json.c_str());
  } else {
    std::printf("%s %d passed, %d failed\n", label.c_str(), summary.passed, summary.failed);
    if (summary.failed > 0) {
      std::printf("%s details: %s\n", label.c_str(), summary.json.c_str());
    }
  }
}

}  // namespace cppsh
