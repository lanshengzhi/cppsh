#include "cppsh/engine/engine.hpp"
#include "http_curl.hpp"

#include <algorithm>
#include <utility>

namespace cppsh {

// ==================== HeadlessEngine ====================

HeadlessEngine::HeadlessEngine(std::shared_ptr<TextEngine> text_engine, Size initial_viewport)
    : HeadlessEngine(Options{std::move(text_engine), nullptr, initial_viewport, nullptr}) {}

HeadlessEngine::HeadlessEngine(Options options)
    : core_(std::move(options.text_engine)),
      registry_(std::move(options.registry)),
      http_transport_(std::move(options.http_transport)) {
  core_.set_viewport(options.initial_viewport);
  js_ = std::make_unique<JsRuntime>(registry_, make_services());
}

JsHostServices HeadlessEngine::make_services() {
  JsHostServices svc;
  svc.schedule_timer = [this](uint32_t id, uint64_t delay_ms, bool repeat) {
    timers_.push_back(ScheduledTimer{id, now_ms_ + delay_ms, delay_ms, repeat});
  };
  svc.cancel_timer = [this](uint32_t id) {
    std::erase_if(timers_, [id](const ScheduledTimer& t) { return t.id == id; });
  };
  svc.start_fetch = [this](uint64_t pid, HttpRequest req) {
    HttpResponse resp = http_transport_ ? http_transport_(req) : detail::perform_curl_request(req);
    if (js_) {
      js_->settle_fetch(pid, resp);
    }
  };
  svc.clipboard_write = [this](uint64_t pid, std::string text) {
    clipboard_text_ = std::move(text);
    if (js_) {
      js_->settle_promise(pid, NativeAsyncResult::resolve(NativeValue(nullptr)));
    }
  };
  svc.clipboard_read = [this](uint64_t pid) {
    if (js_) {
      js_->settle_promise(pid, NativeAsyncResult::resolve(NativeValue(clipboard_text_)));
    }
  };
  svc.post_async_result = [this](uint64_t pid, NativeAsyncResult res) {
    if (js_) {
      js_->settle_promise(pid, res);
    }
  };
  return svc;
}

TurnResult HeadlessEngine::load_module(std::string_view source, std::string_view filename) {
  TurnResult res;
  res.js = js_->eval_module(source, filename);
  if (!res.js.ok) return res;
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::reload_module(std::string_view source, std::string_view filename) {
  TurnResult res;
  auto saved_timers = std::move(timers_);
  timers_.clear();
  auto next_js = std::make_unique<JsRuntime>(registry_, make_services());
  res.js = next_js->eval_module(source, filename);
  if (!res.js.ok) {
    timers_ = std::move(saved_timers);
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

TurnResult HeadlessEngine::dispatch_scroll(NodeId node_id, ScrollMetrics metrics) {
  TurnResult res;
  res.js = js_->dispatch_scroll(node_id, metrics);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_dismiss(NodeId node_id) {
  TurnResult res;
  res.js = js_->dispatch_dismiss(node_id);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_close(NodeId node_id) {
  TurnResult res;
  res.js = js_->dispatch_close(node_id);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_native_event(NodeId node_id, const NativeValue& payload) {
  TurnResult res;
  res.js = js_->dispatch_native_event(node_id, payload);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

TurnResult HeadlessEngine::dispatch_key_down(NodeId node_id, const KeyEvent& key_event) {
  TurnResult res;
  res.js = js_->dispatch_key_down(node_id, key_event);
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

MountBatch HeadlessEngine::resize(Size size) {
  core_.set_viewport(size);
  return core_.commit();
}

MountBatch HeadlessEngine::resize_window(NodeId window_id, Size size) {
  core_.set_window_size(window_id, size);
  return core_.commit();
}

TurnResult HeadlessEngine::advance_time(uint64_t ms) {
  TurnResult res;
  uint64_t target = now_ms_ + ms;

  for (;;) {
    auto best = timers_.end();
    for (auto it = timers_.begin(); it != timers_.end(); ++it) {
      if (it->due_ms <= target) {
        if (best == timers_.end() || it->due_ms < best->due_ms) {
          best = it;
        }
      }
    }
    if (best == timers_.end()) break;

    ScheduledTimer fired = *best;
    now_ms_ = fired.due_ms;
    if (fired.repeat) {
      best->due_ms = now_ms_ + std::max<uint64_t>(1, fired.interval_ms);
    } else {
      timers_.erase(best);
    }

    auto r = js_->fire_timer(fired.id);
    if (!r.ok && res.js.ok) {
      res.js = std::move(r);
    }
  }

  now_ms_ = target;
  auto ops = js_->take_ops();
  core_.apply(ops);
  res.batch = core_.commit();
  return res;
}

// ==================== Engine (dual-thread) ====================

Engine::Engine(Config config)
    : config_(std::move(config)), inbox_(std::make_shared<SharedInbox>()) {
  worker_ = std::thread([this]() { thread_main(); });
}

Engine::~Engine() {
  stop();
}

void Engine::load_module(std::string source, std::string filename) {
  inbox_->push(CmdLoad{std::move(source), std::move(filename), false});
}

void Engine::reload_module(std::string source, std::string filename) {
  inbox_->push(CmdLoad{std::move(source), std::move(filename), true});
}

void Engine::dispatch_press(NodeId node_id) {
  inbox_->push(CmdPress{node_id});
}

void Engine::dispatch_change_text(NodeId node_id, std::string text) {
  inbox_->push(CmdChangeText{node_id, std::move(text)});
}

void Engine::dispatch_submit(NodeId node_id, std::string text) {
  inbox_->push(CmdSubmit{node_id, std::move(text)});
}

void Engine::dispatch_scroll(NodeId node_id, ScrollMetrics metrics) {
  {
    std::lock_guard lock(inbox_->mu);
    if (inbox_->stopped) return;
    // Coalesce consecutive scroll events for the same node so fast wheel/touchpad stays butter smooth.
    if (!inbox_->queue.empty()) {
      if (auto* prev = std::get_if<CmdScroll>(&inbox_->queue.back()); prev && prev->node_id == node_id) {
        prev->metrics = metrics;
        return;
      }
    }
    inbox_->queue.push_back(CmdScroll{node_id, metrics});
  }
  inbox_->cv.notify_one();
}

void Engine::dispatch_dismiss(NodeId node_id) {
  inbox_->push(CmdDismiss{node_id});
}

void Engine::dispatch_close(NodeId node_id) {
  inbox_->push(CmdClose{node_id});
}

void Engine::dispatch_native_event(NodeId node_id, NativeValue payload) {
  inbox_->push(CmdNativeEvent{node_id, std::move(payload)});
}

void Engine::dispatch_key_down(NodeId node_id, KeyEvent key_event) {
  inbox_->push(CmdKeyDown{node_id, std::move(key_event)});
}

void Engine::resize(Size size) {
  resize_window(kRootNodeId, size);
}

void Engine::resize_window(NodeId window_id, Size size) {
  {
    std::lock_guard lock(inbox_->mu);
    if (inbox_->stopped) return;
    if (!inbox_->queue.empty()) {
      if (auto* prev = std::get_if<CmdResize>(&inbox_->queue.back());
          prev && prev->window_id == window_id) {
        prev->size = size;
        return;
      }
    }
    inbox_->queue.push_back(CmdResize{window_id, size});
  }
  inbox_->cv.notify_one();
}

void Engine::stop() {
  {
    std::lock_guard lock(inbox_->mu);
    if (inbox_->stopped) return;
    inbox_->stopped = true;
    inbox_->queue.push_back(CmdStop{});
  }
  inbox_->cv.notify_one();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void Engine::thread_main() {
  std::shared_ptr<TextEngine> text_engine;
  if (config_.text_engine_factory) {
    text_engine = config_.text_engine_factory();
  }

  Core core(std::move(text_engine));
  core.set_viewport(config_.initial_viewport);

  uint64_t runtime_gen = 1;
  std::vector<LiveTimer> live_timers;
  std::string fallback_clipboard;

  auto inbox = inbox_;
  auto transport = config_.http_transport;
  auto clipboard = config_.clipboard;

  auto make_services = [&](uint64_t gen) -> JsHostServices {
    JsHostServices svc;
    svc.schedule_timer = [&live_timers, gen](uint32_t id, uint64_t delay_ms, bool repeat) {
      auto now = Clock::now();
      auto dur = std::chrono::milliseconds(delay_ms);
      live_timers.push_back(LiveTimer{id, gen, now + dur, dur, repeat});
    };
    svc.cancel_timer = [&live_timers, gen](uint32_t id) {
      std::erase_if(live_timers,
                    [id, gen](const LiveTimer& t) { return t.generation == gen && t.id == id; });
    };
    svc.start_fetch = [inbox, transport, gen](uint64_t pid, HttpRequest req) {
      std::thread([inbox, transport, gen, pid, req = std::move(req)]() {
        HttpResponse resp = transport ? transport(req) : detail::perform_curl_request(req);
        inbox->push(CmdSettleFetch{gen, pid, std::move(resp)});
      }).detach();
    };
    svc.clipboard_write = [inbox, clipboard, &fallback_clipboard, gen](uint64_t pid,
                                                                       std::string text) {
      if (clipboard.write_text) {
        clipboard.write_text(std::move(text), [inbox, gen, pid](NativeAsyncResult res) {
          inbox->push(CmdSettlePromise{gen, pid, std::move(res)});
        });
      } else {
        fallback_clipboard = std::move(text);
        inbox->push(CmdSettlePromise{gen, pid, NativeAsyncResult::resolve(NativeValue(nullptr))});
      }
    };
    svc.clipboard_read = [inbox, clipboard, &fallback_clipboard, gen](uint64_t pid) {
      if (clipboard.read_text) {
        clipboard.read_text([inbox, gen, pid](NativeAsyncResult res) {
          inbox->push(CmdSettlePromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(
            CmdSettlePromise{gen, pid, NativeAsyncResult::resolve(NativeValue(fallback_clipboard))});
      }
    };
    svc.post_async_result = [inbox, gen](uint64_t pid, NativeAsyncResult res) {
      inbox->push(CmdSettlePromise{gen, pid, std::move(res)});
    };
    return svc;
  };

  auto js = std::make_unique<JsRuntime>(config_.registry, make_services(runtime_gen));

  auto commit_and_emit = [&](const JsEvalResult& eval_res, bool clear_err_on_ok) {
    if (!eval_res.ok) {
      if (config_.on_error) config_.on_error(eval_res.error);
    } else if (clear_err_on_ok) {
      if (config_.on_error_clear) config_.on_error_clear();
    }
    auto ops = js->take_ops();
    core.apply(ops);
    auto batch = core.commit();
    if (!batch.empty() && config_.on_mount) {
      config_.on_mount(std::move(batch));
    }
  };

  for (;;) {
    std::deque<Command> local;
    {
      std::unique_lock lock(inbox->mu);
      if (inbox->queue.empty()) {
        if (live_timers.empty()) {
          inbox->cv.wait(lock, [&]() { return !inbox->queue.empty(); });
        } else {
          auto earliest = live_timers.front().due;
          for (const auto& t : live_timers) {
            if (t.due < earliest) earliest = t.due;
          }
          inbox->cv.wait_until(lock, earliest, [&]() { return !inbox->queue.empty(); });
        }
      }
      local.swap(inbox->queue);
    }

    bool should_exit = false;
    for (auto& cmd : local) {
      if (std::holds_alternative<CmdStop>(cmd)) {
        should_exit = true;
        break;
      }

      if (auto* load = std::get_if<CmdLoad>(&cmd)) {
        if (!load->is_reload) {
          auto r = js->eval_module(load->source, load->filename);
          commit_and_emit(r, true);
        } else {
          uint64_t next_gen = runtime_gen + 1;
          auto saved_timers = std::move(live_timers);
          live_timers.clear();
          auto next_js = std::make_unique<JsRuntime>(config_.registry, make_services(next_gen));
          auto r = next_js->eval_module(load->source, load->filename);
          if (!r.ok) {
            live_timers = std::move(saved_timers);
            if (config_.on_error) config_.on_error(r.error);
          } else {
            runtime_gen = next_gen;
            js = std::move(next_js);
            core.reset();
            commit_and_emit(r, true);
          }
        }
      } else if (auto* press = std::get_if<CmdPress>(&cmd)) {
        commit_and_emit(js->dispatch_press(press->node_id), false);
      } else if (auto* chg = std::get_if<CmdChangeText>(&cmd)) {
        commit_and_emit(js->dispatch_change_text(chg->node_id, chg->text), false);
      } else if (auto* sub = std::get_if<CmdSubmit>(&cmd)) {
        commit_and_emit(js->dispatch_submit(sub->node_id, sub->text), false);
      } else if (auto* scr = std::get_if<CmdScroll>(&cmd)) {
        commit_and_emit(js->dispatch_scroll(scr->node_id, scr->metrics), false);
      } else if (auto* dis = std::get_if<CmdDismiss>(&cmd)) {
        commit_and_emit(js->dispatch_dismiss(dis->node_id), false);
      } else if (auto* cls = std::get_if<CmdClose>(&cmd)) {
        commit_and_emit(js->dispatch_close(cls->node_id), false);
      } else if (auto* nev = std::get_if<CmdNativeEvent>(&cmd)) {
        commit_and_emit(js->dispatch_native_event(nev->node_id, nev->payload), false);
      } else if (auto* kd = std::get_if<CmdKeyDown>(&cmd)) {
        commit_and_emit(js->dispatch_key_down(kd->node_id, kd->key_event), false);
      } else if (auto* rsz = std::get_if<CmdResize>(&cmd)) {
        core.set_window_size(rsz->window_id, rsz->size);
        auto batch = core.commit();
        if (!batch.empty() && config_.on_mount) {
          config_.on_mount(std::move(batch));
        }
      } else if (auto* sp = std::get_if<CmdSettlePromise>(&cmd)) {
        if (sp->generation == runtime_gen) {
          commit_and_emit(js->settle_promise(sp->promise_id, sp->result), false);
        }
      } else if (auto* sf = std::get_if<CmdSettleFetch>(&cmd)) {
        if (sf->generation == runtime_gen) {
          commit_and_emit(js->settle_fetch(sf->promise_id, sf->response), false);
        }
      }
    }

    if (should_exit) break;

    // Fire any due timers
    auto now = Clock::now();
    std::vector<uint32_t> due_ids;
    for (auto it = live_timers.begin(); it != live_timers.end();) {
      if (it->generation != runtime_gen) {
        it = live_timers.erase(it);
        continue;
      }
      if (it->due <= now) {
        due_ids.push_back(it->id);
        if (it->repeat) {
          it->due = now + std::max(std::chrono::milliseconds(1), it->interval);
          ++it;
        } else {
          it = live_timers.erase(it);
        }
      } else {
        ++it;
      }
    }

    for (uint32_t tid : due_ids) {
      commit_and_emit(js->fire_timer(tid), false);
    }
  }
}

}  // namespace cppsh
