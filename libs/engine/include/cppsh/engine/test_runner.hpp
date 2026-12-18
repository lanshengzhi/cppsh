#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "cppsh/core/text.hpp"
#include "cppsh/engine/engine.hpp"

namespace cppsh {

struct HeadlessTestOptions {
  Size viewport{480.0f, 680.0f};
  std::shared_ptr<TextEngine> text_engine;
  std::shared_ptr<const NativeRegistry> registry;
};

struct HeadlessTestReport {
  bool load_ok = true;
  std::string load_error;
  TestRunSummary summary;
  size_t initial_mount_items = 0;
  size_t allocated_nodes = 0;
  double load_ms = 0.0;
};

// Runs a compiled TSX test bundle on a fresh HeadlessEngine. Diagnostics from `console.*`
// are routed to stderr so stdout remains valid JSON for CLI consumption.
HeadlessTestReport run_headless_tests(std::string_view source, std::string_view filename,
                                      HeadlessTestOptions options = {});

// Prints trace diagnostics to stderr and either JSON or a human summary to stdout.
void print_test_report(std::string_view tag, const HeadlessTestReport& report, bool json_out,
                       bool trace);

}  // namespace cppsh
