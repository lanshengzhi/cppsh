#include "cppsh/engine/engine.hpp"

#include <utility>

namespace cppsh {

HeadlessEngine::HeadlessEngine(std::shared_ptr<TextEngine> text_engine, Size initial_viewport)
    : core_(std::move(text_engine)), js_(std::make_unique<JsRuntime>()) {
  core_.set_viewport(initial_viewport);
}

TurnResult HeadlessEngine::load_module(std::string_view source, std::string_view filename) {
  TurnResult res;
  res.js = js_->eval_module(source, filename);
  if (!res.js.ok) {
    return res;
  }
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::reload_module(std::string_view source, std::string_view filename) {
  TurnResult res;
  auto next_js = std::make_unique<JsRuntime>();
  res.js = next_js->eval_module(source, filename);
  if (!res.js.ok) {
    // Keep existing UI and JS runtime intact while showing error overlay!
    return res;
  }
  auto ops = next_js->take_ops();
  js_ = std::move(next_js);
  core_.reset();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_press(NodeId node_id) {
  TurnResult res;
  res.js = js_->dispatch_press(node_id);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_change_text(NodeId node_id, std::string_view text) {
  TurnResult res;
  res.js = js_->dispatch_change_text(node_id, text);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_submit(NodeId node_id, std::string_view text) {
  TurnResult res;
  res.js = js_->dispatch_submit(node_id, text);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_scroll(NodeId node_id, Point offset) {
  TurnResult res;
  res.js = js_->dispatch_scroll(node_id, offset);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

MountBatch HeadlessEngine::resize(Size size) {
  core_.set_viewport(size);
  return core_.commit();
}

Engine::Engine(Config config) : config_(std::move(config)) {
  worker_ = std::thread([this]() { thread_main(); });
}

Engine::~Engine() {
  stop();
}

void Engine::enqueue(Command cmd) {
  {
    std::lock_guard lock(mu_);
    if (stopped_) return;
    queue_.push_back(std::move(cmd));
  }
  cv_.notify_one();
}

void Engine::load_module(std::string source, std::string filename) {
  enqueue(CmdLoad{std::move(source), std::move(filename), false});
}

void Engine::reload_module(std::string source, std::string filename) {
  enqueue(CmdLoad{std::move(source), std::move(filename), true});
}

void Engine::dispatch_press(NodeId node_id) {
  enqueue(CmdPress{node_id});
}

void Engine::dispatch_change_text(NodeId node_id, std::string text) {
  enqueue(CmdChangeText{node_id, std::move(text)});
}

void Engine::dispatch_submit(NodeId node_id, std::string text) {
  enqueue(CmdSubmit{node_id, std::move(text)});
}

void Engine::dispatch_scroll(NodeId node_id, Point offset) {
  enqueue(CmdScroll{node_id, offset});
}

void Engine::resize(Size size) {
  {
    std::lock_guard lock(mu_);
    if (stopped_) return;
    if (!queue_.empty() && std::holds_alternative<CmdResize>(queue_.back())) {
      std::get<CmdResize>(queue_.back()).size = size;
      return;
    }
    queue_.push_back(CmdResize{size});
  }
  cv_.notify_one();
}

void Engine::stop() {
  {
    std::lock_guard lock(mu_);
    if (stopped_) return;
    stopped_ = true;
    queue_.push_back(CmdStop{});
  }
  cv_.notify_one();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void Engine::thread_main() {
  std::shared_ptr<TextEngine> text_engine;
  if (config_.text_engine_factory) {
    text_engine = config_.text_engine_factory();
  }
  HeadlessEngine headless(std::move(text_engine), config_.initial_viewport);

  auto report_turn = [&](TurnResult& turn, bool clear_err_on_ok) {
    if (!turn.js.ok) {
      if (config_.on_error) config_.on_error(turn.js.error);
    } else if (clear_err_on_ok) {
      if (config_.on_error_clear) config_.on_error_clear();
    }
    if (!turn.batch.empty() && config_.on_mount) {
      config_.on_mount(std::move(turn.batch));
    }
  };

  for (;;) {
    std::deque<Command> local;
    {
      std::unique_lock lock(mu_);
      cv_.wait(lock, [this]() { return !queue_.empty(); });
      local.swap(queue_);
    }

    bool should_exit = false;
    for (auto& cmd : local) {
      if (std::holds_alternative<CmdStop>(cmd)) {
        should_exit = true;
        break;
      }

      if (auto* load = std::get_if<CmdLoad>(&cmd)) {
        auto turn = load->is_reload ? headless.reload_module(load->source, load->filename)
                                    : headless.load_module(load->source, load->filename);
        report_turn(turn, true);
      } else if (auto* press = std::get_if<CmdPress>(&cmd)) {
        auto turn = headless.dispatch_press(press->node_id);
        report_turn(turn, false);
      } else if (auto* chg = std::get_if<CmdChangeText>(&cmd)) {
        auto turn = headless.dispatch_change_text(chg->node_id, chg->text);
        report_turn(turn, false);
      } else if (auto* sub = std::get_if<CmdSubmit>(&cmd)) {
        auto turn = headless.dispatch_submit(sub->node_id, sub->text);
        report_turn(turn, false);
      } else if (auto* scr = std::get_if<CmdScroll>(&cmd)) {
        auto turn = headless.dispatch_scroll(scr->node_id, scr->offset);
        report_turn(turn, false);
      } else if (auto* rsz = std::get_if<CmdResize>(&cmd)) {
        auto batch = headless.resize(rsz->size);
        if (!batch.empty() && config_.on_mount) {
          config_.on_mount(std::move(batch));
        }
      }
    }

    if (should_exit) {
      break;
    }
  }
}

}  // namespace cppsh
