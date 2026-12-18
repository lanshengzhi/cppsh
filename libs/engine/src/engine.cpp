#include "cppsh/engine/engine.hpp"
#include "http_curl.hpp"
#include "ws_curl.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <utility>

namespace cppsh {

namespace {

PointerEvent translate_captured_pointer_event(const Core& core,
                                              const JsRuntime& js,
                                              NodeId node_id,
                                              PointerEvent ev) noexcept {
  NodeId cap_id = js.pointer_capture_target(ev.pointer_id);
  if (cap_id != kInvalidNodeId && cap_id != node_id) {
    if (auto origin = core.node_viewport_origin(cap_id)) {
      ev.x = ev.client_x - origin->x;
      ev.y = ev.client_y - origin->y;
    }
  }
  return ev;
}

// Simple KV store: strictly in-memory when `path` is empty (isolated per Engine),
// or persistent length-prefixed UTF-8 binary file with atomic rename when `path` is explicit.
class FileStorage {
 public:
  explicit FileStorage(std::string path) : path_(std::move(path)) {
    if (!path_.empty()) {
      load();
    }
  }

  std::optional<std::string> get(std::string_view key) const {
    auto it = map_.find(std::string(key));
    if (it == map_.end()) return std::nullopt;
    return it->second;
  }

  void set(std::string_view key, std::string_view val) {
    map_[std::string(key)] = std::string(val);
    save();
  }

  void remove(std::string_view key) {
    if (map_.erase(std::string(key)) > 0) save();
  }

  void clear() {
    if (!map_.empty()) {
      map_.clear();
      save();
    }
  }

  std::vector<std::string> keys() const {
    std::vector<std::string> out;
    out.reserve(map_.size());
    for (const auto& [k, _] : map_) out.push_back(k);
    return out;
  }

 private:
  void load() {
    if (path_.empty()) return;
    std::ifstream ifs(path_, std::ios::binary);
    if (!ifs) return;
    uint32_t count = 0;
    if (!ifs.read(reinterpret_cast<char*>(&count), sizeof(count))) return;
    if (count > 1000000) return;
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t klen = 0, vlen = 0;
      if (!ifs.read(reinterpret_cast<char*>(&klen), sizeof(klen))) break;
      if (klen > 10 * 1024 * 1024) break;
      std::string k(klen, '\0');
      if (!ifs.read(k.data(), klen)) break;
      if (!ifs.read(reinterpret_cast<char*>(&vlen), sizeof(vlen))) break;
      if (vlen > 50 * 1024 * 1024) break;
      std::string v(vlen, '\0');
      if (!ifs.read(v.data(), vlen)) break;
      map_[std::move(k)] = std::move(v);
    }
  }

  void save() const {
    if (path_.empty()) return;
    std::error_code ec;
    std::filesystem::path p(path_);
    if (p.has_parent_path()) {
      std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::filesystem::path tmp = p;
    tmp += ".tmp";
    {
      std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
      if (!ofs) return;
      uint32_t count = static_cast<uint32_t>(map_.size());
      ofs.write(reinterpret_cast<const char*>(&count), sizeof(count));
      for (const auto& [k, v] : map_) {
        uint32_t klen = static_cast<uint32_t>(k.size());
        uint32_t vlen = static_cast<uint32_t>(v.size());
        ofs.write(reinterpret_cast<const char*>(&klen), sizeof(klen));
        ofs.write(k.data(), klen);
        ofs.write(reinterpret_cast<const char*>(&vlen), sizeof(vlen));
        ofs.write(v.data(), vlen);
      }
    }
    std::filesystem::rename(tmp, p, ec);
  }

  std::string path_;
  std::unordered_map<std::string, std::string> map_;
};

// Bounded, lazily-started, cleanly-cancellable HTTP worker pool (zero detached threads!).
class HttpWorkerPool {
 public:
  explicit HttpWorkerPool(size_t max_workers = 4) : max_workers_(max_workers) {}

  ~HttpWorkerPool() { stop(); }

  void enqueue(std::function<void(const std::atomic<bool>&)> task) {
    std::lock_guard lock(mu_);
    if (stopped_) return;
    tasks_.push_back(std::move(task));
    if (workers_.size() < max_workers_ && workers_.size() < tasks_.size()) {
      workers_.emplace_back([this]() { worker_loop(); });
    }
    cv_.notify_one();
  }

  void stop() {
    {
      std::lock_guard lock(mu_);
      if (stopped_) return;
      stopped_ = true;
      cancel_flag_.store(true, std::memory_order_relaxed);
      tasks_.clear();
    }
    cv_.notify_all();
    for (auto& w : workers_) {
      if (w.joinable()) w.join();
    }
    workers_.clear();
  }

 private:
  void worker_loop() {
    for (;;) {
      std::function<void(const std::atomic<bool>&)> task;
      {
        std::unique_lock lock(mu_);
        cv_.wait(lock, [this]() { return stopped_ || !tasks_.empty(); });
        if (stopped_) return;
        task = std::move(tasks_.front());
        tasks_.pop_front();
      }
      if (task) task(cancel_flag_);
    }
  }

  size_t max_workers_ = 4;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::function<void(const std::atomic<bool>&)>> tasks_;
  std::vector<std::thread> workers_;
  bool stopped_ = false;
  std::atomic<bool> cancel_flag_{false};
};

// Settles any dynamic-height <List> layout feedback into the same atomic MountBatch.
// Zero-cost O(1) branch when no dynamic lists exist.
void settle_dynamic_lists(Core& core, JsRuntime& js, MountBatch& batch) {
  if (!js.has_dynamic_lists()) return;
  constexpr int kMaxSettlePasses = 4;
  auto get_frame = [&core](NodeId id) { return core.node_frame(id); };
  for (int pass = 0; pass < kMaxSettlePasses; ++pass) {
    if (!js.sync_list_layouts(get_frame)) break;
    auto follow_ops = js.take_ops();
    if (follow_ops.empty()) break;
    core.apply(follow_ops);
    MountBatch next_batch = core.commit();
    if (!next_batch.empty()) {
      batch.commit_id = next_batch.commit_id;
      batch.items.reserve(batch.items.size() + next_batch.items.size());
      for (auto& item : next_batch.items) {
        batch.items.push_back(std::move(item));
      }
    }
  }
}

void deliver_selection_events(Core& core, JsRuntime& js, MountBatch& batch) {
  // Selection changes are produced and consumed entirely on the Engine thread (no GTK round-trip).
  for (int iter = 0; iter < 8; ++iter) {
    auto ev = core.take_pending_selection_event();
    auto inp_evs = core.take_pending_input_selection_events();
    if (!ev.has_value() && inp_evs.empty()) break;
    if (ev.has_value()) {
      auto res = js.dispatch_selection_change(*ev);
      (void)res;
    }
    for (const auto& iev : inp_evs) {
      auto res = js.dispatch_input_selection_change(iev);
      (void)res;
    }
    auto ops = js.take_ops();
    if (!ops.empty()) {
      core.apply(ops);
      MountBatch extra = core.commit();
      settle_dynamic_lists(core, js, extra);
      for (auto& item : extra.items) {
        batch.items.push_back(std::move(item));
      }
    }
  }
}

MountBatch commit_and_settle(Core& core, JsRuntime& js) {
  auto ops = js.take_ops();
  core.apply(ops);
  MountBatch batch = core.commit();
  settle_dynamic_lists(core, js, batch);
  deliver_selection_events(core, js, batch);
  return batch;
}

const char* tag_name(Tag tag) noexcept {
  switch (tag) {
    case Tag::View: return "view";
    case Tag::Text: return "text";
    case Tag::Scroll: return "scroll";
    case Tag::Input: return "input";
    case Tag::Image: return "image";
    case Tag::Overlay: return "overlay";
    case Tag::Window: return "window";
    case Tag::Native: return "native";
    case Tag::Icon: return "icon";
    case Tag::Selectable: return "selectable";
  }
  return "view";
}

uint64_t to_uint64_clamped(double d) {
  if (!std::isfinite(d) || d <= 0.0) return 0;
  // 2^64 is the smallest double strictly greater than UINT64_MAX (which rounds up to 2^64).
  if (d >= 18446744073709551616.0) return UINT64_MAX;
  return static_cast<uint64_t>(d);
}

NativeValue serialize_test_node(Core& core, JsRuntime& js, NodeId id) {
  NativeValue::Object obj;
  obj["id"] = static_cast<double>(id);
  obj["tag"] = tag_name(js.node_tag(id));
  if (auto tid = js.node_test_id(id)) obj["testID"] = *tid;
  if (auto txt = core.node_plain_text(id); txt.has_value() && !txt->empty()) obj["text"] = *txt;
  if (auto ph = js.node_placeholder(id)) obj["placeholder"] = *ph;
  obj["focused"] = js.focused_node() == id;
  if (auto frame = core.node_frame(id)) {
    obj["frame"] = NativeValue::Object{
        {"x", frame->x}, {"y", frame->y}, {"width", frame->width}, {"height", frame->height}};
  }
  NativeValue::Array kids;
  for (NodeId cid : js.child_nodes(id)) {
    kids.push_back(serialize_test_node(core, js, cid));
  }
  obj["children"] = std::move(kids);
  return NativeValue(std::move(obj));
}

}  // namespace

// ==================== HeadlessEngine ====================\n

HeadlessEngine::HeadlessEngine(std::shared_ptr<TextEngine> text_engine, Size initial_viewport)
    : HeadlessEngine(Options{std::move(text_engine), nullptr, initial_viewport, nullptr, {}, {}}) {}

HeadlessEngine::HeadlessEngine(Options options)
    : core_(std::move(options.text_engine)),
      registry_(std::move(options.registry)),
      http_transport_(std::move(options.http_transport)),
      ws_transport_(std::move(options.ws_transport)),
      desktop_services_(std::move(options.desktop_services)),
      initial_viewport_(options.initial_viewport) {
  env_.window_size = options.initial_viewport;
  core_.set_viewport(options.initial_viewport);
  js_ = std::make_unique<JsRuntime>(registry_, make_services());
  js_->set_env(env_);
}

HeadlessEngine::~HeadlessEngine() {
  {
    std::lock_guard lock(async_queue_->mu);
    async_queue_->alive = false;
    async_queue_->pending.clear();
  }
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
    if (js_ && js_->has_test_http_handler()) {
      js_->call_test_http_handler(pid, req);
      return;
    }
    HttpResponse resp = http_transport_ ? http_transport_(req) : detail::perform_curl_request(req);
    if (js_) {
      js_->settle_fetch(pid, resp);
    }
  };
  svc.clipboard_write = [this](uint64_t pid, std::string text) {
    if (desktop_services_.clipboard_write_text) {
      desktop_services_.clipboard_write_text(std::move(text), [this, pid](DesktopVoidResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else {
      clipboard_text_ = std::move(text);
      if (js_) {
        js_->settle_promise(pid, NativeAsyncResult::resolve(NativeValue(nullptr)));
      }
    }
  };
  svc.clipboard_read = [this](uint64_t pid) {
    if (desktop_services_.clipboard_read_text) {
      desktop_services_.clipboard_read_text([this, pid](DesktopStringResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      js_->settle_promise(pid, NativeAsyncResult::resolve(NativeValue(clipboard_text_)));
    }
  };
  svc.get_selected_text = [this]() { return core_.selected_text(); };
  svc.clear_selection = [this]() { core_.clear_selection(); };
  svc.clipboard_write_image = [this](uint64_t pid, ClipboardImage img) {
    if (desktop_services_.clipboard_write_image) {
      desktop_services_.clipboard_write_image(std::move(img), [this, pid](DesktopVoidResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else {
      clipboard_image_ = std::move(img);
      if (js_) js_->settle_desktop_promise(pid, DesktopVoidResult::success());
    }
  };
  svc.clipboard_read_image = [this](uint64_t pid) {
    if (desktop_services_.clipboard_read_image) {
      desktop_services_.clipboard_read_image([this, pid](DesktopImageResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      if (clipboard_image_.has_value()) {
        js_->settle_desktop_promise(pid, DesktopImageResult::ok_image(*clipboard_image_));
      } else {
        js_->settle_desktop_promise(pid, DesktopImageResult::empty());
      }
    }
  };
  svc.open_file_dialog = [this](uint64_t pid, OpenFileDialogOptions opts) {
    if (desktop_services_.open_file_dialog) {
      desktop_services_.open_file_dialog(std::move(opts), [this, pid](DesktopPathsResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      js_->settle_desktop_promise(
          pid, DesktopPathsResult::fail("openFileDialog desktop service unavailable"));
    }
  };
  svc.open_folder_dialog = [this](uint64_t pid, OpenFolderDialogOptions opts) {
    if (desktop_services_.open_folder_dialog) {
      desktop_services_.open_folder_dialog(std::move(opts), [this, pid](DesktopPathsResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      js_->settle_desktop_promise(
          pid, DesktopPathsResult::fail("openFolderDialog desktop service unavailable"));
    }
  };
  svc.save_file_dialog = [this](uint64_t pid, SaveFileDialogOptions opts) {
    if (desktop_services_.save_file_dialog) {
      desktop_services_.save_file_dialog(std::move(opts), [this, pid](DesktopPathResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      js_->settle_desktop_promise(
          pid, DesktopPathResult::fail("saveFileDialog desktop service unavailable"));
    }
  };
  svc.open_external = [this](uint64_t pid, std::string uri) {
    if (desktop_services_.open_external) {
      desktop_services_.open_external(std::move(uri), [this, pid](DesktopVoidResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      js_->settle_desktop_promise(
          pid, DesktopVoidResult::fail("openExternal desktop service unavailable"));
    }
  };
  svc.notify = [this](uint64_t pid, NotificationOptions opts) {
    if (desktop_services_.notify) {
      desktop_services_.notify(std::move(opts), [this, pid](DesktopVoidResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      js_->settle_desktop_promise(pid, DesktopVoidResult::fail("notify desktop service unavailable"));
    }
  };
  svc.window_action = [this](uint64_t pid, WindowActionRequest req) {
    if (desktop_services_.window_action) {
      desktop_services_.window_action(std::move(req), [this, pid](DesktopVoidResult res) {
        if (js_) js_->settle_desktop_promise(pid, std::move(res));
      });
    } else if (js_) {
      js_->settle_desktop_promise(
          pid, DesktopVoidResult::fail("windowAction desktop service unavailable"));
    }
  };
  auto async_queue = async_queue_;
  svc.post_async_result = [this, queue = std::move(async_queue)](uint64_t pid, NativeAsyncResult res) {
    if (std::this_thread::get_id() == queue->engine_thread_id) {
      if (js_) js_->settle_promise(pid, std::move(res));
      return;
    }
    std::lock_guard lock(queue->mu);
    if (!queue->alive) return;
    queue->pending.emplace_back(pid, std::move(res));
  };
  svc.ws_connect = [this](uint64_t ws_id, WsConnectRequest req) {
    if (js_ && js_->has_test_ws_handler()) {
      js_->call_test_ws_handler("onConnect", ws_id, NativeValue::Object{
          {"url", req.url}, {"protocols", [&]() {
            NativeValue::Array arr;
            for (const auto& p : req.protocols) arr.push_back(p);
            return NativeValue(arr);
          }()}});
      return;
    }
    if (ws_transport_.connect) ws_transport_.connect(ws_id, std::move(req));
  };
  svc.ws_send = [this](uint64_t ws_id, WsFrame frame) {
    if (js_ && js_->has_test_ws_handler()) {
      js_->call_test_ws_handler("onSend", ws_id, NativeValue::Object{
          {"isBinary", frame.is_binary},
          {"text", std::string(frame.data.begin(), frame.data.end())}});
      return;
    }
    if (ws_transport_.send) ws_transport_.send(ws_id, std::move(frame));
  };
  svc.ws_close = [this](uint64_t ws_id, uint16_t code, std::string reason) {
    if (js_ && js_->has_test_ws_handler()) {
      js_->call_test_ws_handler("onClose", ws_id, NativeValue::Object{
          {"code", static_cast<double>(code)}, {"reason", std::move(reason)}});
      return;
    }
    if (ws_transport_.close) ws_transport_.close(ws_id, code, std::move(reason));
  };
  svc.query_caret_rect = [this](NodeId id, const InputProps* latest_props) {
    return core_.node_caret_rect(id, latest_props);
  };
  svc.query_input_selection = [this](NodeId id) { return core_.input_selection(id); };
  svc.set_input_selection = [this](NodeId id,
                                   uint32_t s,
                                   uint32_t e,
                                   const InputProps* latest_props) {
    return core_.set_input_selection(id, s, e, latest_props);
  };
  svc.insert_input_text = [this](NodeId id,
                                 std::string_view text,
                                 std::optional<uint32_t> rs,
                                 std::optional<uint32_t> re,
                                 const InputProps* latest_props) -> std::optional<std::string> {
    auto res = core_.insert_input_text(id, text, rs, re, latest_props);
    if (!res.text_changed) return std::nullopt;
    return core_.input_text(id);
  };
  svc.query_node_measure = [this](NodeId id) { return core_.node_measure(id); };
  svc.query_scroll_metrics = [this](NodeId id) { return core_.node_scroll_metrics(id); };
  svc.query_scroll_horizontal = [this](NodeId id) { return core_.node_scroll_is_horizontal(id); };
  svc.storage.get = [this](std::string_view k) -> std::optional<std::string> {
    auto it = storage_.find(std::string(k));
    if (it == storage_.end()) return std::nullopt;
    return it->second;
  };
  svc.storage.set = [this](std::string_view k, std::string_view v) {
    storage_[std::string(k)] = std::string(v);
  };
  svc.storage.remove = [this](std::string_view k) { storage_.erase(std::string(k)); };
  svc.storage.clear = [this]() { storage_.clear(); };
  svc.storage.keys = [this]() {
    std::vector<std::string> ks;
    ks.reserve(storage_.size());
    for (const auto& [k, _] : storage_) ks.push_back(k);
    return ks;
  };
  svc.flush_sync = [this]() {
    drain_async_completions();
    if (js_) commit_and_settle(core_, *js_);
  };
  svc.test_action = [this](const NativeValue& req) -> NativeValue {
    return handle_test_action(req);
  };
  return svc;
}

NativeValue HeadlessEngine::handle_test_action(const NativeValue& req) {
  if (!req.is_object() || !js_) return NativeValue(nullptr);
  const auto& o = req.as_object();
  std::string op;
  if (auto it = o.find("op"); it != o.end()) op = it->second.as_string();
  NodeId id = kInvalidNodeId;
  if (auto it = o.find("node"); it != o.end()) {
    id = static_cast<NodeId>(it->second.as_number(0));
  }

  TurnResult tr;
  auto check_js = [](const TurnResult& r) -> NativeValue {
    if (!r.js.ok) return NativeValue::Object{{"error", r.js.error}};
    return NativeValue(nullptr);
  };

  if (op == "press") {
    tr = dispatch_press(js_->resolve_press_target(id));
    return check_js(tr);
  } else if (op == "typeText") {
    std::string text;
    if (auto it = o.find("text"); it != o.end()) text = it->second.as_string();
    if (core_.is_input_node(id) && !core_.is_node_disabled(id)) {
      auto focus_res = dispatch_focus(id);
      if (!focus_res.js.ok) return NativeValue::Object{{"error", focus_res.js.error}};
      auto edit = core_.insert_input_text(id, text, std::nullopt, std::nullopt, nullptr);
      if (edit.text_changed) {
        std::string txt = core_.input_text(id).value_or("");
        js_->sync_input_value(id, txt);
        tr = dispatch_change_text(id, txt);
        if (!tr.js.ok) return NativeValue::Object{{"error", tr.js.error}};
      }
      commit_and_settle(core_, *js_);
      return check_js(tr);
    }
  } else if (op == "keyDown" || op == "keyUp") {
    KeyEvent ev{};
    if (auto it = o.find("key"); it != o.end()) ev.key = it->second.as_string();
    if (auto it = o.find("ctrl"); it != o.end()) ev.ctrl = it->second.as_bool();
    if (auto it = o.find("shift"); it != o.end()) ev.shift = it->second.as_bool();
    if (auto it = o.find("alt"); it != o.end()) ev.alt = it->second.as_bool();
    if (auto it = o.find("meta"); it != o.end()) ev.meta = it->second.as_bool();
    if (op == "keyDown")
      tr = dispatch_key_down(id, ev);
    else
      tr = dispatch_key_up(id, ev);
    return check_js(tr);
  } else if (op == "scroll") {
    ScrollMetrics m{};
    m.x = static_cast<float>(o.contains("dx") ? o.at("dx").as_number(0) : 0);
    m.y = static_cast<float>(o.contains("dy") ? o.at("dy").as_number(0) : 0);
    tr = dispatch_scroll(id, m);
    return check_js(tr);
  } else if (op == "advanceTime") {
    drain_async_completions();
    tr = advance_time(to_uint64_clamped(o.contains("ms") ? o.at("ms").as_number(0) : 0));
    return check_js(tr);
  } else if (op == "setColorScheme") {
    std::string s = o.contains("scheme") ? o.at("scheme").as_string() : "light";
    tr = set_color_scheme(s == "dark" ? ColorScheme::Dark : ColorScheme::Light);
    return check_js(tr);
  } else if (op == "setClipboardText") {
    set_clipboard_text(o.contains("text") ? o.at("text").as_string() : "");
  } else if (op == "emitHostEvent") {
    std::string mod = o.contains("module") ? o.at("module").as_string() : "";
    std::string ev = o.contains("event") ? o.at("event").as_string() : "";
    tr = emit_host_event(std::move(mod), std::move(ev),
                         o.contains("payload") ? o.at("payload") : NativeValue(nullptr));
    return check_js(tr);
  } else if (op == "emitWsEvent") {
    WsEvent ev{};
    ev.ws_id = to_uint64_clamped(o.contains("wsId") ? o.at("wsId").as_number(0) : 0);
    if (o.contains("event") && o.at("event").is_object()) {
      const auto& e = o.at("event").as_object();
      std::string type = e.contains("type") ? e.at("type").as_string() : "";
      if (type == "open")
        ev.kind = WsEvent::Kind::Open;
      else if (type == "message")
        ev.kind = WsEvent::Kind::Message;
      else if (type == "close")
        ev.kind = WsEvent::Kind::Close;
      else
        ev.kind = WsEvent::Kind::Error;
      if (e.contains("data")) {
        std::string s = e.at("data").as_string();
        ev.payload.assign(s.begin(), s.end());
      }
      if (e.contains("code")) {
        ev.close_code = static_cast<uint16_t>(std::clamp(
            to_uint64_clamped(e.at("code").as_number(1000)), uint64_t{0}, uint64_t{65535}));
      }
      if (e.contains("reason")) ev.close_reason = e.at("reason").as_string();
      if (e.contains("wasClean")) ev.was_clean = e.at("wasClean").as_bool(true);
      if (e.contains("message")) ev.error = e.at("message").as_string();
    }
    tr = dispatch_ws_event(ev);
    return check_js(tr);
  } else if (op == "resize") {
    float w = static_cast<float>(o.contains("width") ? o.at("width").as_number(480) : 480);
    float h = static_cast<float>(o.contains("height") ? o.at("height").as_number(680) : 680);
    resize(Size{w, h});
  } else if (op == "resetTestState") {
    timers_.clear();
    now_ms_ = 0;
    storage_.clear();
    clipboard_text_.clear();
    clipboard_image_.reset();
    env_.color_scheme = ColorScheme::Light;
    resize(initial_viewport_);
    if (js_) js_->set_env(env_);
  } else if (op == "query") {
    std::string by = o.contains("by") ? o.at("by").as_string() : "tree";
    std::string val = o.contains("value") ? o.at("value").as_string() : "";
    NativeValue::Array matches;
    if (by == "testID") {
      NodeId nid = js_->find_by_test_id(val);
      if (nid != kInvalidNodeId && core_.node_exists(nid)) {
        matches.push_back(serialize_test_node(core_, *js_, nid));
      }
      return NativeValue(std::move(matches));
    }
    std::function<void(NodeId)> visit = [&](NodeId nid) {
      if (!core_.node_exists(nid)) return;
      if (by == "tree") {
        matches.push_back(serialize_test_node(core_, *js_, nid));
        return;
      }
      bool hit = false;
      if (by == "placeholder") {
        auto ph = js_->node_placeholder(nid);
        hit = ph.has_value() && *ph == val;
      } else if (by == "text") {
        auto txt = core_.node_plain_text(nid);
        hit = txt.has_value() && *txt == val;
      }
      if (hit) {
        matches.push_back(serialize_test_node(core_, *js_, nid));
        if (by == "text")
          return; // outermost match wins
      }
      for (NodeId cid : js_->child_nodes(nid))
        visit(cid);
    };
    if (by == "tree") {
      visit(kRootNodeId);
    } else {
      for (NodeId cid : js_->child_nodes(kRootNodeId))
        visit(cid);
    }
    return NativeValue(std::move(matches));
  }
  return NativeValue(nullptr);
}

TurnResult HeadlessEngine::load_module(std::string_view source, std::string_view filename) {
  TurnResult res;
  res.js = js_->eval_module(source, filename);
  if (!res.js.ok) return res;
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::reload_module(std::string_view source, std::string_view filename) {
  TurnResult res;
  auto saved_timers = std::move(timers_);
  timers_.clear();
  auto next_js = std::make_unique<JsRuntime>(registry_, make_services());
  next_js->set_env(env_);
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
  settle_dynamic_lists(core_, *js_, res.batch);
  return res;
}

TurnResult HeadlessEngine::dispatch_press(NodeId node_id) {
  TurnResult res;
  if (core_.is_node_disabled(node_id)) return res;
  core_.set_keyboard_focus_modality(false);
  res.js = js_->dispatch_press(node_id);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_span_press(NodeId text_node, Points x, Points y) {
  TurnResult res;
  NodeId span = core_.hit_test_span(text_node, x, y);
  if (span != kInvalidNodeId && !core_.is_node_disabled(span)) {
    res.js = js_->dispatch_press(span);
  }
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_span_hover(NodeId text_node, Points x, Points y, bool inside) {
  TurnResult res;
  core_.handle_span_hover(text_node, x, y, inside);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_change_text(NodeId node_id, std::string_view text) {
  TurnResult res;
  res.js = js_->dispatch_change_text(node_id, text);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_submit(NodeId node_id, std::string_view text) {
  TurnResult res;
  res.js = js_->dispatch_submit(node_id, text);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_scroll(NodeId node_id, ScrollMetrics metrics) {
  TurnResult res;
  core_.record_scroll_offset(node_id, Point{metrics.x, metrics.y});
  if (metrics.content_width <= 0.0f && metrics.content_height <= 0.0f) {
    if (auto csz = core_.node_scroll_content_size(node_id)) {
      metrics.content_width = csz->width;
      metrics.content_height = csz->height;
    }
  }
  res.js = js_->dispatch_scroll(node_id, metrics);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_dismiss(NodeId node_id) {
  TurnResult res;
  res.js = js_->dispatch_dismiss(node_id);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_close(NodeId node_id) {
  TurnResult res;
  res.js = js_->dispatch_close(node_id);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_native_event(NodeId node_id, const NativeValue& payload) {
  TurnResult res;
  res.js = js_->dispatch_native_event(node_id, payload);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_key_down(NodeId node_id, const KeyEvent& key_event) {
  TurnResult res;
  if (key_event.key != "Shift" && key_event.key != "Control" && key_event.key != "Alt" &&
      key_event.key != "Meta") {
    core_.set_keyboard_focus_modality(true);
  }
  NodeId js_target = node_id;
  if (js_target == kInvalidNodeId && js_->focused_node() == kInvalidNodeId &&
      core_.selection_scope_root() != kInvalidNodeId) {
    js_target = core_.selection_scope_root();
  }
  res.js = js_->dispatch_key_down(js_target, key_event, /*apply_input_default=*/false);
  res.default_prevented = res.js.default_prevented;
  {
    auto ops = js_->take_ops();
    core_.apply(ops);
  }
  core_.set_focused_node(js_->focused_node());

  if (res.js.ok && !res.default_prevented) {
    NodeId target = (node_id != kInvalidNodeId) ? node_id : js_->focused_node();
    bool input_handled = false;
    if (core_.is_input_node(target)) {
      InputEditResult edit = core_.handle_input_key_down(target, key_event);
      input_handled = edit.handled;
      if (edit.clipboard_write.has_value()) {
        if (desktop_services_.clipboard_write_text) {
          desktop_services_.clipboard_write_text(*edit.clipboard_write, nullptr);
        }
        clipboard_text_ = *edit.clipboard_write;
      }
      if (edit.request_paste) {
        bool has_on_paste = core_.input_has_on_paste(target);
        ClipboardFormats fmt;
        bool probed = false;
        if (has_on_paste && desktop_services_.clipboard_probe) {
          desktop_services_.clipboard_probe([&](ClipboardFormats f) {
            fmt = f;
            probed = true;
          });
        }
        std::string paste_text;
        bool has_paste_text = false;
        if (!has_on_paste || !probed || fmt.has_text) {
          if (desktop_services_.clipboard_read_text) {
            desktop_services_.clipboard_read_text([&](DesktopStringResult r) {
              if (r.ok) {
                paste_text = std::move(r.value);
                has_paste_text = true;
              }
            });
          } else {
            paste_text = clipboard_text_;
            has_paste_text = true;
          }
        }
        bool prevent_default = false;
        if (has_on_paste) {
          PasteEvent pev;
          pev.has_text = has_paste_text && !paste_text.empty();
          pev.has_image = probed ? fmt.has_image : clipboard_image_.has_value();
          pev.text_length = static_cast<uint32_t>(paste_text.size());
          auto pr = js_->dispatch_paste(target, pev);
          if (!pr.ok) res.js = pr;
          prevent_default = !pr.ok || pr.default_prevented;
          if (pr.default_prevented) res.default_prevented = true;
        }
        if (!prevent_default && has_paste_text && !paste_text.empty()) {
          InputEditResult pasted = core_.handle_input_paste(target, paste_text);
          if (pasted.text_changed) edit.text_changed = true;
        }
      }
      if (edit.text_changed) {
        std::string txt = core_.input_text(target).value_or("");
        js_->sync_input_value(target, txt);
        auto r = js_->dispatch_change_text(target, txt);
        if (!r.ok) res.js = std::move(r);
      }
      if (res.js.ok && edit.submitted) {
        std::string txt = core_.input_text(target).value_or("");
        auto r = js_->dispatch_submit(target, txt);
        if (!r.ok) res.js = std::move(r);
      }
    }
    if (!input_handled) {
      if ((key_event.ctrl || key_event.meta) && !key_event.alt &&
          (key_event.key == "c" || key_event.key == "C")) {
        if (core_.has_selection()) {
          std::string txt = core_.selected_text();
          if (!txt.empty()) {
            if (desktop_services_.clipboard_write_text) {
              desktop_services_.clipboard_write_text(txt, nullptr);
            }
            clipboard_text_ = std::move(txt);
          }
        }
      } else if (key_event.key == "Escape" && core_.has_selection()) {
        core_.clear_selection();
      }
    }
  }

  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_key_up(NodeId node_id, const KeyEvent& key_event) {
  TurnResult res;
  res.js = js_->dispatch_key_up(node_id, key_event);
  res.default_prevented = res.js.default_prevented;
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_hover_in(NodeId node_id) {
  TurnResult res;
  core_.set_node_hovered(node_id, true);
  res.js = js_->dispatch_hover_in(node_id);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_hover_out(NodeId node_id) {
  TurnResult res;
  core_.set_node_hovered(node_id, false);
  res.js = js_->dispatch_hover_out(node_id);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_native_hover(NodeId node_id, bool hovered) {
  TurnResult res;
  core_.set_node_hovered(node_id, hovered);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_native_active(NodeId node_id, bool pressed) {
  TurnResult res;
  core_.set_node_pressed(node_id, pressed);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_focus(NodeId node_id) {
  TurnResult res;
  if (core_.is_node_disabled(node_id)) return res;
  res.js = js_->dispatch_focus(node_id);
  auto ops = js_->take_ops();
  core_.apply(ops);
  core_.set_focused_node(js_->focused_node());
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_blur(NodeId node_id) {
  TurnResult res;
  res.js = js_->dispatch_blur(node_id);
  auto ops = js_->take_ops();
  core_.apply(ops);
  core_.set_focused_node(js_->focused_node());
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_pointer_down(NodeId node_id,
                                                 const PointerEvent& event,
                                                 int click_count) {
  TurnResult res;
  core_.set_keyboard_focus_modality(false);
  PointerEvent ev = event;
  int effective_click_count = (click_count > 1) ? click_count : ev.click_count;
  ev.click_count = effective_click_count;
  res.js = js_->dispatch_pointer_down(node_id, ev);
  auto ops = js_->take_ops();
  core_.apply(ops);
  if (res.js.ok && core_.is_input_node(node_id) && ev.button == 0) {
    core_.clear_selection();
    if (js_->focused_node() != node_id) {
      auto fr = js_->dispatch_focus(node_id);
      if (!fr.ok) res.js = std::move(fr);
      auto fops = js_->take_ops();
      core_.apply(fops);
      core_.set_focused_node(js_->focused_node());
    }
    core_.handle_input_pointer_down(node_id, ev.x, ev.y, ev.shift, effective_click_count);
  } else if (js_->pointer_capture_target(ev.pointer_id) == kInvalidNodeId) {
    if (ev.button == 0) core_.set_node_pressed(node_id, true);
    core_.handle_pointer_down(node_id, ev);
    if (core_.is_selecting(ev.pointer_id) && core_.is_input_node(js_->focused_node())) {
      auto br = js_->blur_focused();
      if (!br.ok && res.js.ok) res.js = std::move(br);
      auto bops = js_->take_ops();
      core_.apply(bops);
      core_.set_focused_node(js_->focused_node());
    }
  } else if (ev.button == 0) {
    core_.clear_selection();
  }
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_pointer_move(NodeId node_id, const PointerEvent& event) {
  TurnResult res;
  PointerEvent adjusted = translate_captured_pointer_event(core_, *js_, node_id, event);
  res.js = js_->dispatch_pointer_move(node_id, adjusted);
  auto ops = js_->take_ops();
  core_.apply(ops);
  NodeId target = (js_->pointer_capture_target(event.pointer_id) != kInvalidNodeId)
                      ? js_->pointer_capture_target(event.pointer_id)
                      : node_id;
  if (core_.is_input_node(target)) {
    core_.handle_input_pointer_move(target, adjusted.x, adjusted.y);
  }
  if (js_->pointer_capture_target(event.pointer_id) == kInvalidNodeId &&
      core_.is_selecting(event.pointer_id)) {
    core_.handle_pointer_move(node_id, event);
  }
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_pointer_up(NodeId node_id, const PointerEvent& event) {
  TurnResult res;
  NodeId target = (js_->pointer_capture_target(event.pointer_id) != kInvalidNodeId)
                      ? js_->pointer_capture_target(event.pointer_id)
                      : node_id;
  PointerEvent adjusted = translate_captured_pointer_event(core_, *js_, node_id, event);
  res.js = js_->dispatch_pointer_up(node_id, adjusted);
  auto ops = js_->take_ops();
  core_.apply(ops);
  core_.set_node_pressed(target, false);
  if (core_.is_input_node(target)) {
    core_.handle_input_pointer_up(target);
  }
  if (core_.is_selecting(event.pointer_id)) {
    core_.handle_pointer_up(node_id, event);
  }
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_context_menu(NodeId node_id, const ContextMenuEvent& event) {
  TurnResult res;
  res.js = js_->dispatch_context_menu(node_id, event);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

MountBatch HeadlessEngine::clear_selection() {
  core_.clear_selection();
  return commit_and_settle(core_, *js_);
}

TurnResult HeadlessEngine::dispatch_file_drop(NodeId node_id, const FileDropEvent& event) {
  TurnResult res;
  res.js = js_->dispatch_file_drop(node_id, event);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_window_bounds_change(NodeId window_id,
                                                         const WindowBounds& bounds) {
  TurnResult res;
  res.js = js_->dispatch_window_bounds_change(window_id, bounds);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_menu_select(uint64_t menu_id, std::string_view item_id) {
  TurnResult res;
  res.js = js_->dispatch_menu_select(menu_id, item_id);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_menu_close(uint64_t menu_id) {
  TurnResult res;
  res.js = js_->dispatch_menu_close(menu_id);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::emit_host_event(std::string module,
                                           std::string event,
                                           NativeValue payload) {
  TurnResult res;
  res.js = js_->dispatch_host_event(module, event, payload);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_input_scroll(NodeId node_id, Points dx, Points dy) {
  TurnResult res;
  core_.handle_input_scroll(node_id, dx, dy);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_ime_preedit(NodeId node_id,
                                                std::string_view preedit,
                                                uint32_t cursor_bytes) {
  TurnResult res;
  NodeId target = (node_id != kInvalidNodeId) ? node_id : js_->focused_node();
  core_.handle_input_ime_preedit(target, preedit, cursor_bytes);
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_ime_commit(NodeId node_id, std::string_view text) {
  TurnResult res;
  NodeId target = (node_id != kInvalidNodeId) ? node_id : js_->focused_node();
  if (core_.is_input_node(target)) {
    InputEditResult edit = core_.handle_input_ime_commit(target, text);
    if (edit.text_changed) {
      std::string txt = core_.input_text(target).value_or("");
      js_->sync_input_value(target, txt);
      res.js = js_->dispatch_change_text(target, txt);
    }
  }
  res.batch = commit_and_settle(core_, *js_);
  return res;
}
void HeadlessEngine::drain_async_completions() {
  if (!js_) return;
  for (int iter = 0; iter < 16; ++iter) {
    std::vector<std::pair<uint64_t, NativeAsyncResult>> batch;
    {
      std::lock_guard lock(async_queue_->mu);
      if (async_queue_->pending.empty()) break;
      batch.swap(async_queue_->pending);
    }
    for (auto& [pid, res] : batch) {
      js_->settle_promise(pid, res);
    }
    commit_and_settle(core_, *js_);
  }
}

MountBatch HeadlessEngine::resize(Size size) {
  env_.window_size = size;
  js_->set_env(env_);
  auto ops = js_->take_ops();
  core_.apply(ops);
  core_.set_viewport(size);
  MountBatch batch = core_.commit();
  settle_dynamic_lists(core_, *js_, batch);
  return batch;
}

MountBatch HeadlessEngine::resize_window(NodeId window_id, Size size) {
  if (window_id == kRootNodeId) return resize(size);
  core_.set_window_size(window_id, size);
  MountBatch batch = core_.commit();
  settle_dynamic_lists(core_, *js_, batch);
  return batch;
}

TurnResult HeadlessEngine::set_color_scheme(ColorScheme scheme) {
  TurnResult res;
  env_.color_scheme = scheme;
  js_->set_env(env_);
  res.js = js_->drain_jobs();
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::set_scale_factor(float scale) {
  TurnResult res;
  env_.scale_factor = scale;
  core_.set_scale_factor(scale);
  js_->set_env(env_);
  res.js = js_->drain_jobs();
  res.batch = commit_and_settle(core_, *js_);
  return res;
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
  res.batch = commit_and_settle(core_, *js_);
  return res;
}

TurnResult HeadlessEngine::dispatch_ws_event(const WsEvent& event) {
  TurnResult res;
  res.js = js_->dispatch_ws_event(event);
  res.batch = commit_and_settle(core_, *js_);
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

void Engine::dispatch_span_press(NodeId text_node, Points x, Points y) {
  inbox_->push(CmdSpanPress{text_node, x, y});
}

void Engine::dispatch_span_hover(NodeId text_node, Points x, Points y, bool inside) {
  {
    std::lock_guard lock(inbox_->mu);
    if (inbox_->stopped) return;
    if (!inbox_->queue.empty()) {
      if (auto* prev = std::get_if<CmdSpanHover>(&inbox_->queue.back());
          prev && prev->text_node == text_node) {
        prev->x = x;
        prev->y = y;
        prev->inside = inside;
        return;
      }
    }
    inbox_->queue.push_back(CmdSpanHover{text_node, x, y, inside});
  }
  inbox_->cv.notify_one();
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
    if (!inbox_->queue.empty()) {
      if (auto* prev = std::get_if<CmdScroll>(&inbox_->queue.back());
          prev && prev->node_id == node_id) {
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

void Engine::dispatch_key_up(NodeId node_id, KeyEvent key_event) {
  inbox_->push(CmdKeyUp{node_id, std::move(key_event)});
}

void Engine::dispatch_hover_in(NodeId node_id) {
  inbox_->push(CmdHoverIn{node_id});
}

void Engine::dispatch_hover_out(NodeId node_id) {
  inbox_->push(CmdHoverOut{node_id});
}

void Engine::dispatch_native_hover(NodeId node_id, bool hovered) {
  {
    std::lock_guard lock(inbox_->mu);
    if (inbox_->stopped) return;
    if (!inbox_->queue.empty()) {
      if (auto* prev = std::get_if<CmdNativeHover>(&inbox_->queue.back());
          prev && prev->node_id == node_id) {
        prev->hovered = hovered;
        return;
      }
    }
    inbox_->queue.push_back(CmdNativeHover{node_id, hovered});
  }
  inbox_->cv.notify_one();
}

void Engine::dispatch_native_active(NodeId node_id, bool pressed) {
  inbox_->push(CmdNativeActive{node_id, pressed});
}

void Engine::dispatch_focus(NodeId node_id) {
  inbox_->push(CmdFocus{node_id});
}

void Engine::dispatch_blur(NodeId node_id) {
  inbox_->push(CmdBlur{node_id});
}

void Engine::dispatch_pointer_down(NodeId node_id, PointerEvent event, int click_count) {
  inbox_->push(CmdPointerDown{node_id, event, click_count});
}

void Engine::dispatch_pointer_move(NodeId node_id, PointerEvent event) {
  {
    std::lock_guard lock(inbox_->mu);
    if (inbox_->stopped) return;
    if (!inbox_->queue.empty()) {
      if (auto* prev = std::get_if<CmdPointerMove>(&inbox_->queue.back());
          prev && prev->node_id == node_id && prev->event.pointer_id == event.pointer_id) {
        prev->event = event;
        return;
      }
    }
    inbox_->queue.push_back(CmdPointerMove{node_id, event});
  }
  inbox_->cv.notify_one();
}

void Engine::dispatch_pointer_up(NodeId node_id, PointerEvent event) {
  inbox_->push(CmdPointerUp{node_id, event});
}

void Engine::dispatch_context_menu(NodeId node_id, ContextMenuEvent event) {
  inbox_->push(CmdContextMenu{node_id, event});
}

void Engine::dispatch_input_scroll(NodeId node_id, Points dx, Points dy) {
  inbox_->push(CmdInputScroll{node_id, dx, dy});
}

void Engine::dispatch_ime_preedit(NodeId node_id, std::string preedit, uint32_t cursor_bytes) {
  inbox_->push(CmdImePreedit{node_id, std::move(preedit), cursor_bytes});
}

void Engine::dispatch_ime_commit(NodeId node_id, std::string text) {
  inbox_->push(CmdImeCommit{node_id, std::move(text)});
}

void Engine::clear_selection() {
  inbox_->push(CmdClearSelection{});
}
void Engine::dispatch_file_drop(NodeId node_id, FileDropEvent event) {
  inbox_->push(CmdFileDrop{node_id, std::move(event)});
}

void Engine::dispatch_window_bounds_change(NodeId window_id, WindowBounds bounds) {
  {
    std::lock_guard lock(inbox_->mu);
    if (inbox_->stopped) return;
    if (!inbox_->queue.empty()) {
      if (auto* prev = std::get_if<CmdWindowBounds>(&inbox_->queue.back());
          prev && prev->window_id == window_id) {
        prev->bounds = bounds;
        return;
      }
    }
    inbox_->queue.push_back(CmdWindowBounds{window_id, bounds});
  }
  inbox_->cv.notify_one();
}

void Engine::dispatch_menu_select(uint64_t menu_id, std::string item_id) {
  inbox_->push(CmdMenuSelect{menu_id, std::move(item_id)});
}

void Engine::dispatch_menu_close(uint64_t menu_id) {
  inbox_->push(CmdMenuClose{menu_id});
}

void Engine::emit_host_event(std::string module, std::string event, NativeValue payload) {
  inbox_->push(CmdHostEvent{std::move(module), std::move(event), std::move(payload)});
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

void Engine::set_color_scheme(ColorScheme scheme) {
  inbox_->push(CmdColorScheme{scheme});
}

void Engine::set_scale_factor(float scale) {
  inbox_->push(CmdScaleFactor{scale});
}

void Engine::set_devtools_enabled(bool enabled) { inbox_->push(CmdDevtools{enabled}); }

void Engine::request_snapshot(SnapshotSink callback) {
  inbox_->push(CmdInspect{std::move(callback)});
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
  EnvState env{config_.initial_viewport, config_.initial_color_scheme, config_.initial_scale_factor};
  core.set_viewport(env.window_size);
  core.set_scale_factor(env.scale_factor);

  FileStorage storage(config_.storage_path);
  HttpWorkerPool http_pool(4);
  detail::CurlHttpRunner curl_runner;
  detail::WsCurlManager ws_manager([inbox = inbox_](uint64_t gen, WsEvent ev) {
    inbox->push(CmdWsEvent{gen, std::move(ev)});
  });

  uint64_t runtime_gen = 1;
  std::vector<LiveTimer> live_timers;
  std::string fallback_clipboard;
  std::optional<ClipboardImage> fallback_clipboard_image;
  struct MockFetchKey {
    uint64_t gen = 0;
    uint64_t fid = 0;
    bool operator==(const MockFetchKey&) const noexcept = default;
  };
  struct MockFetchKeyHash {
    size_t operator()(const MockFetchKey& k) const noexcept {
      size_t h1 = std::hash<uint64_t>{}(k.gen);
      size_t h2 = std::hash<uint64_t>{}(k.fid);
      return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
  };
  std::unordered_map<MockFetchKey, std::shared_ptr<std::atomic<bool>>, MockFetchKeyHash>
      mock_fetch_cancels;

  auto cancel_mock_generation = [&mock_fetch_cancels](uint64_t gen) {
    for (auto it = mock_fetch_cancels.begin(); it != mock_fetch_cancels.end();) {
      if (it->first.gen == gen) {
        it->second->store(true, std::memory_order_relaxed);
        it = mock_fetch_cancels.erase(it);
      } else {
        ++it;
      }
    }
  };

  auto inbox = inbox_;
  auto transport = config_.http_transport;
  auto clipboard = config_.clipboard;
  auto desktop = config_.desktop_services;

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
    svc.start_fetch = [&http_pool, &curl_runner, &mock_fetch_cancels, inbox, transport, gen](
                          uint64_t fid, HttpRequest req) {
      if (transport) {
        auto req_cancel = std::make_shared<std::atomic<bool>>(false);
        mock_fetch_cancels[MockFetchKey{gen, fid}] = req_cancel;
        http_pool.enqueue([inbox, transport, gen, fid, req_cancel, req = std::move(req)](
                              const std::atomic<bool>& pool_cancel) {
          if (pool_cancel.load(std::memory_order_relaxed) ||
              req_cancel->load(std::memory_order_relaxed)) {
            return;
          }
          HttpResponse resp = transport(req);
          if (!pool_cancel.load(std::memory_order_relaxed) &&
              !req_cancel->load(std::memory_order_relaxed)) {
            inbox->push(CmdSettleFetch{gen, fid, std::move(resp)});
          }
        });
      } else {
        detail::CurlStreamCallbacks cbs;
        cbs.on_headers = [inbox, gen, fid](HttpResponseHead head) {
          inbox->push(CmdFetchHeaders{gen, fid, std::move(head)});
        };
        cbs.on_chunk = [inbox, gen, fid](std::vector<uint8_t> chunk) {
          inbox->push(CmdFetchChunk{gen, fid, std::move(chunk)});
        };
        cbs.on_end = [inbox, gen, fid](std::string err) {
          inbox->push(CmdFetchEnd{gen, fid, std::move(err)});
        };
        curl_runner.start(gen, fid, std::move(req), std::move(cbs));
      }
    };
    svc.cancel_fetch = [&curl_runner, &mock_fetch_cancels, transport, gen](uint64_t fid) {
      if (transport) {
        if (auto it = mock_fetch_cancels.find(MockFetchKey{gen, fid});
            it != mock_fetch_cancels.end()) {
          it->second->store(true, std::memory_order_relaxed);
          mock_fetch_cancels.erase(it);
        }
      } else {
        curl_runner.cancel(gen, fid);
      }
    };
    svc.clipboard_write = [inbox, clipboard, desktop, &fallback_clipboard, gen](uint64_t pid,
                                                                                std::string text) {
      if (desktop.clipboard_write_text) {
        desktop.clipboard_write_text(std::move(text), [inbox, gen, pid](DesktopVoidResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else if (clipboard.write_text) {
        clipboard.write_text(std::move(text), [inbox, gen, pid](NativeAsyncResult res) {
          inbox->push(CmdSettlePromise{gen, pid, std::move(res)});
        });
      } else {
        fallback_clipboard = std::move(text);
        inbox->push(CmdSettlePromise{gen, pid, NativeAsyncResult::resolve(NativeValue(nullptr))});
      }
    };
    svc.clipboard_read = [inbox, clipboard, desktop, &fallback_clipboard, gen](uint64_t pid) {
      if (desktop.clipboard_read_text) {
        desktop.clipboard_read_text([inbox, gen, pid](DesktopStringResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else if (clipboard.read_text) {
        clipboard.read_text([inbox, gen, pid](NativeAsyncResult res) {
          inbox->push(CmdSettlePromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(
            CmdSettlePromise{gen, pid, NativeAsyncResult::resolve(NativeValue(fallback_clipboard))});
      }
    };
    svc.get_selected_text = [&core]() { return core.selected_text(); };
    svc.clear_selection = [&core]() { core.clear_selection(); };
    svc.clipboard_write_image = [inbox, desktop, &fallback_clipboard_image, gen](
                                    uint64_t pid, ClipboardImage img) {
      if (desktop.clipboard_write_image) {
        desktop.clipboard_write_image(std::move(img), [inbox, gen, pid](DesktopVoidResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else {
        fallback_clipboard_image = std::move(img);
        inbox->push(CmdSettleDesktopPromise{gen, pid, DesktopVoidResult::success()});
      }
    };
    svc.clipboard_read_image = [inbox, desktop, &fallback_clipboard_image, gen](uint64_t pid) {
      if (desktop.clipboard_read_image) {
        desktop.clipboard_read_image([inbox, gen, pid](DesktopImageResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else if (fallback_clipboard_image.has_value()) {
        inbox->push(CmdSettleDesktopPromise{
            gen, pid, DesktopImageResult::ok_image(*fallback_clipboard_image)});
      } else {
        inbox->push(CmdSettleDesktopPromise{gen, pid, DesktopImageResult::empty()});
      }
    };
    svc.open_file_dialog = [inbox, desktop, gen](uint64_t pid, OpenFileDialogOptions opts) {
      if (desktop.open_file_dialog) {
        desktop.open_file_dialog(std::move(opts), [inbox, gen, pid](DesktopPathsResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(CmdSettleDesktopPromise{
            gen, pid, DesktopPathsResult::fail("openFileDialog desktop service unavailable")});
      }
    };
    svc.open_folder_dialog = [inbox, desktop, gen](uint64_t pid, OpenFolderDialogOptions opts) {
      if (desktop.open_folder_dialog) {
        desktop.open_folder_dialog(std::move(opts), [inbox, gen, pid](DesktopPathsResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(CmdSettleDesktopPromise{
            gen, pid, DesktopPathsResult::fail("openFolderDialog desktop service unavailable")});
      }
    };
    svc.save_file_dialog = [inbox, desktop, gen](uint64_t pid, SaveFileDialogOptions opts) {
      if (desktop.save_file_dialog) {
        desktop.save_file_dialog(std::move(opts), [inbox, gen, pid](DesktopPathResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(CmdSettleDesktopPromise{
            gen, pid, DesktopPathResult::fail("saveFileDialog desktop service unavailable")});
      }
    };
    svc.open_external = [inbox, desktop, gen](uint64_t pid, std::string uri) {
      if (desktop.open_external) {
        desktop.open_external(std::move(uri), [inbox, gen, pid](DesktopVoidResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(CmdSettleDesktopPromise{
            gen, pid, DesktopVoidResult::fail("openExternal desktop service unavailable")});
      }
    };
    svc.notify = [inbox, desktop, gen](uint64_t pid, NotificationOptions opts) {
      if (desktop.notify) {
        desktop.notify(std::move(opts), [inbox, gen, pid](DesktopVoidResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(CmdSettleDesktopPromise{
            gen, pid, DesktopVoidResult::fail("notify desktop service unavailable")});
      }
    };
    svc.window_action = [inbox, desktop, gen](uint64_t pid, WindowActionRequest req) {
      if (desktop.window_action) {
        desktop.window_action(std::move(req), [inbox, gen, pid](DesktopVoidResult res) {
          inbox->push(CmdSettleDesktopPromise{gen, pid, std::move(res)});
        });
      } else {
        inbox->push(CmdSettleDesktopPromise{
            gen, pid, DesktopVoidResult::fail("windowAction desktop service unavailable")});
      }
    };
    svc.post_async_result = [inbox, gen](uint64_t pid, NativeAsyncResult res) {
      inbox->push(CmdSettlePromise{gen, pid, std::move(res)});
    };
    svc.ws_connect = [&ws_manager, gen](uint64_t ws_id, WsConnectRequest req) {
      ws_manager.connect(gen, ws_id, std::move(req));
    };
    svc.ws_send = [&ws_manager, gen](uint64_t ws_id, WsFrame frame) {
      ws_manager.send(gen, ws_id, std::move(frame));
    };
    svc.ws_close = [&ws_manager, gen](uint64_t ws_id, uint16_t code, std::string reason) {
      ws_manager.close(gen, ws_id, code, std::move(reason));
    };
    svc.query_caret_rect = [&core](NodeId id, const InputProps* latest_props) {
      return core.node_caret_rect(id, latest_props);
    };
    svc.query_input_selection = [&core](NodeId id) { return core.input_selection(id); };
    svc.set_input_selection = [&core](NodeId id,
                                      uint32_t s,
                                      uint32_t e,
                                      const InputProps* latest_props) {
      return core.set_input_selection(id, s, e, latest_props);
    };
    svc.insert_input_text = [&core](NodeId id,
                                    std::string_view text,
                                    std::optional<uint32_t> rs,
                                    std::optional<uint32_t> re,
                                    const InputProps* latest_props) -> std::optional<std::string> {
      auto res = core.insert_input_text(id, text, rs, re, latest_props);
      if (!res.text_changed) return std::nullopt;
      return core.input_text(id);
    };
    svc.query_node_measure = [&core](NodeId id) { return core.node_measure(id); };
    svc.query_scroll_metrics = [&core](NodeId id) { return core.node_scroll_metrics(id); };
    svc.query_scroll_horizontal = [&core](NodeId id) { return core.node_scroll_is_horizontal(id); };
    svc.storage.get = [&storage](std::string_view k) { return storage.get(k); };
    svc.storage.set = [&storage](std::string_view k, std::string_view v) { storage.set(k, v); };
    svc.storage.remove = [&storage](std::string_view k) { storage.remove(k); };
    svc.storage.clear = [&storage]() { storage.clear(); };
    svc.storage.keys = [&storage]() { return storage.keys(); };
    return svc;
  };

  auto js = std::make_unique<JsRuntime>(config_.registry, make_services(runtime_gen));
  js->set_env(env);

  auto report_eval = [&](const JsEvalResult& eval_res, bool clear_err_on_ok) {
    if (!eval_res.ok) {
      if (config_.on_error) config_.on_error(eval_res.error);
    } else if (clear_err_on_ok) {
      if (config_.on_error_clear) config_.on_error_clear();
    }
  };

  bool devtools_enabled = false;
  auto flush_commit = [&]() {
    auto batch = commit_and_settle(core, *js);
    uint64_t commit_id = batch.commit_id;
    if (!batch.empty() && config_.on_mount) {
      config_.on_mount(std::move(batch));
    }
    if (devtools_enabled && config_.on_snapshot) {
      config_.on_snapshot(build_inspection_snapshot(core, *js, commit_id));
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
    bool needs_commit = false;

    for (auto& cmd : local) {
      if (std::holds_alternative<CmdStop>(cmd)) {
        should_exit = true;
        break;
      }

      if (auto* load = std::get_if<CmdLoad>(&cmd)) {
        if (needs_commit) {
          flush_commit();
          needs_commit = false;
        }
        if (!load->is_reload) {
          auto r = js->eval_module(load->source, load->filename);
          report_eval(r, true);
          flush_commit();
        } else {
          uint64_t next_gen = runtime_gen + 1;
          auto saved_timers = std::move(live_timers);
          live_timers.clear();
          auto next_js = std::make_unique<JsRuntime>(config_.registry, make_services(next_gen));
          next_js->set_env(env);
          auto r = next_js->eval_module(load->source, load->filename);
          if (!r.ok) {
            curl_runner.cancel_generation(next_gen);
            cancel_mock_generation(next_gen);
            ws_manager.cancel_generation(next_gen);
            live_timers = std::move(saved_timers);
            if (config_.on_error) config_.on_error(r.error);
          } else {
            uint64_t prev_gen = runtime_gen;
            runtime_gen = next_gen;
            ws_manager.cancel_generation(prev_gen);
            curl_runner.cancel_generation(prev_gen);
            cancel_mock_generation(prev_gen);
            js = std::move(next_js);
            core.reset();
            report_eval(r, true);
            flush_commit();
          }
        }
      } else if (auto* dt = std::get_if<CmdDevtools>(&cmd)) {
        devtools_enabled = dt->enabled;
        if (devtools_enabled && config_.on_snapshot) {
          if (needs_commit) {
            flush_commit();
            needs_commit = false;
          } else {
            config_.on_snapshot(build_inspection_snapshot(core, *js));
          }
        }
      } else if (auto* insp = std::get_if<CmdInspect>(&cmd)) {
        if (needs_commit) {
          flush_commit();
          needs_commit = false;
        }
        if (insp->callback) insp->callback(build_inspection_snapshot(core, *js));
      } else if (auto* press = std::get_if<CmdPress>(&cmd)) {
        if (!core.is_node_disabled(press->node_id)) {
          core.set_keyboard_focus_modality(false);
          report_eval(js->dispatch_press(press->node_id), false);
          needs_commit = true;
        }
      } else if (auto* sp = std::get_if<CmdSpanPress>(&cmd)) {
        NodeId span = core.hit_test_span(sp->text_node, sp->x, sp->y);
        if (span != kInvalidNodeId && !core.is_node_disabled(span)) {
          report_eval(js->dispatch_press(span), false);
          needs_commit = true;
        }
      } else if (auto* sh = std::get_if<CmdSpanHover>(&cmd)) {
        core.handle_span_hover(sh->text_node, sh->x, sh->y, sh->inside);
        needs_commit = true;
      } else if (auto* chg = std::get_if<CmdChangeText>(&cmd)) {
        report_eval(js->dispatch_change_text(chg->node_id, chg->text), false);
        needs_commit = true;
      } else if (auto* sub = std::get_if<CmdSubmit>(&cmd)) {
        report_eval(js->dispatch_submit(sub->node_id, sub->text), false);
        needs_commit = true;
      } else if (auto* scr = std::get_if<CmdScroll>(&cmd)) {
        core.record_scroll_offset(scr->node_id, Point{scr->metrics.x, scr->metrics.y});
        ScrollMetrics metrics = scr->metrics;
        if (metrics.content_width <= 0.0f && metrics.content_height <= 0.0f) {
          if (auto csz = core.node_scroll_content_size(scr->node_id)) {
            metrics.content_width = csz->width;
            metrics.content_height = csz->height;
          }
        }
        report_eval(js->dispatch_scroll(scr->node_id, metrics), false);
        needs_commit = true;
      } else if (auto* dis = std::get_if<CmdDismiss>(&cmd)) {
        report_eval(js->dispatch_dismiss(dis->node_id), false);
        needs_commit = true;
      } else if (auto* cls = std::get_if<CmdClose>(&cmd)) {
        report_eval(js->dispatch_close(cls->node_id), false);
        needs_commit = true;
      } else if (auto* nev = std::get_if<CmdNativeEvent>(&cmd)) {
        report_eval(js->dispatch_native_event(nev->node_id, nev->payload), false);
        needs_commit = true;
      } else if (auto* kd = std::get_if<CmdKeyDown>(&cmd)) {
        if (kd->key_event.key != "Shift" && kd->key_event.key != "Control" &&
            kd->key_event.key != "Alt" && kd->key_event.key != "Meta") {
          core.set_keyboard_focus_modality(true);
        }
        NodeId js_target = kd->node_id;
        if (js_target == kInvalidNodeId && js->focused_node() == kInvalidNodeId &&
            core.selection_scope_root() != kInvalidNodeId) {
          js_target = core.selection_scope_root();
        }
        auto kr = js->dispatch_key_down(js_target, kd->key_event, /*apply_input_default=*/false);
        report_eval(kr, false);
        {
          auto ops = js->take_ops();
          core.apply(ops);
        }
        core.set_focused_node(js->focused_node());
        if (kr.ok && !kr.default_prevented) {
          NodeId target = (kd->node_id != kInvalidNodeId) ? kd->node_id : js->focused_node();
          bool input_handled = false;
          if (core.is_input_node(target)) {
            InputEditResult edit = core.handle_input_key_down(target, kd->key_event);
            input_handled = edit.handled;
            if (edit.clipboard_write.has_value()) {
              if (desktop.clipboard_write_text) {
                desktop.clipboard_write_text(*edit.clipboard_write, {});
              } else if (clipboard.write_text) {
                clipboard.write_text(*edit.clipboard_write, {});
              } else {
                fallback_clipboard = *edit.clipboard_write;
              }
            }
            if (edit.request_paste) {
              uint64_t cur_gen = runtime_gen;
              bool has_on_paste = core.input_has_on_paste(target);
              if (has_on_paste && desktop.clipboard_probe) {
                desktop.clipboard_probe([inbox, desktop, cur_gen, target](ClipboardFormats fmt) mutable {
                  if (fmt.has_text && desktop.clipboard_read_text) {
                    desktop.clipboard_read_text(
                        [inbox, cur_gen, target, fmt](DesktopStringResult r) mutable {
                          if (r.ok) {
                            inbox->push(CmdInputPaste{
                                cur_gen, target, std::move(r.value), !r.value.empty(), fmt.has_image});
                          } else {
                            inbox->push(CmdInputPaste{cur_gen, target, {}, false, fmt.has_image});
                          }
                        });
                  } else {
                    inbox->push(CmdInputPaste{cur_gen, target, {}, false, fmt.has_image});
                  }
                });
              } else if (desktop.clipboard_read_text) {
                desktop.clipboard_read_text([inbox, cur_gen, target](DesktopStringResult r) {
                  if (r.ok) {
                    bool non_empty = !r.value.empty();
                    inbox->push(
                        CmdInputPaste{cur_gen, target, std::move(r.value), non_empty, false});
                  }
                });
              } else if (clipboard.read_text) {
                clipboard.read_text([inbox, cur_gen, target](NativeAsyncResult r) {
                  if (r.ok && r.value.is_string()) {
                    bool non_empty = !r.value.as_string().empty();
                    inbox->push(
                        CmdInputPaste{cur_gen, target, r.value.as_string(), non_empty, false});
                  }
                });
              } else {
                bool prevent_default = false;
                if (has_on_paste) {
                  PasteEvent pev;
                  pev.has_text = !fallback_clipboard.empty();
                  pev.has_image = fallback_clipboard_image.has_value();
                  pev.text_length = static_cast<uint32_t>(fallback_clipboard.size());
                  auto pr = js->dispatch_paste(target, pev);
                  report_eval(pr, false);
                  prevent_default = !pr.ok || pr.default_prevented;
                }
                if (!prevent_default && !fallback_clipboard.empty()) {
                  InputEditResult pasted = core.handle_input_paste(target, fallback_clipboard);
                  if (pasted.text_changed) edit.text_changed = true;
                }
              }
            }
            if (edit.text_changed) {
              std::string txt = core.input_text(target).value_or("");
              js->sync_input_value(target, txt);
              report_eval(js->dispatch_change_text(target, txt), false);
            }
            if (edit.submitted) {
              std::string txt = core.input_text(target).value_or("");
              report_eval(js->dispatch_submit(target, txt), false);
            }
          }
          if (!input_handled) {
            if ((kd->key_event.ctrl || kd->key_event.meta) && !kd->key_event.alt &&
                (kd->key_event.key == "c" || kd->key_event.key == "C")) {
              if (core.has_selection()) {
                std::string txt = core.selected_text();
                if (!txt.empty()) {
                  if (desktop.clipboard_write_text) {
                    desktop.clipboard_write_text(std::move(txt), nullptr);
                  } else if (clipboard.write_text) {
                    clipboard.write_text(std::move(txt), nullptr);
                  } else {
                    fallback_clipboard = std::move(txt);
                  }
                }
              }
            } else if (kd->key_event.key == "Escape" && core.has_selection()) {
              core.clear_selection();
            }
          }
        }
        needs_commit = true;
      } else if (auto* ku = std::get_if<CmdKeyUp>(&cmd)) {
        report_eval(js->dispatch_key_up(ku->node_id, ku->key_event), false);
        needs_commit = true;
      } else if (auto* hi = std::get_if<CmdHoverIn>(&cmd)) {
        core.set_node_hovered(hi->node_id, true);
        report_eval(js->dispatch_hover_in(hi->node_id), false);
        needs_commit = true;
      } else if (auto* ho = std::get_if<CmdHoverOut>(&cmd)) {
        core.set_node_hovered(ho->node_id, false);
        report_eval(js->dispatch_hover_out(ho->node_id), false);
        needs_commit = true;
      } else if (auto* nh = std::get_if<CmdNativeHover>(&cmd)) {
        core.set_node_hovered(nh->node_id, nh->hovered);
        needs_commit = true;
      } else if (auto* na = std::get_if<CmdNativeActive>(&cmd)) {
        core.set_node_pressed(na->node_id, na->pressed);
        needs_commit = true;
      } else if (auto* foc = std::get_if<CmdFocus>(&cmd)) {
        if (!core.is_node_disabled(foc->node_id)) {
          report_eval(js->dispatch_focus(foc->node_id), false);
          {
            auto ops = js->take_ops();
            core.apply(ops);
          }
          core.set_focused_node(js->focused_node());
          needs_commit = true;
        }
      } else if (auto* bl = std::get_if<CmdBlur>(&cmd)) {
        report_eval(js->dispatch_blur(bl->node_id), false);
        {
          auto ops = js->take_ops();
          core.apply(ops);
        }
        core.set_focused_node(js->focused_node());
        needs_commit = true;
      } else if (auto* pd = std::get_if<CmdPointerDown>(&cmd)) {
        core.set_keyboard_focus_modality(false);
        PointerEvent ev = pd->event;
        int effective_click_count = (pd->click_count > 1) ? pd->click_count : ev.click_count;
        ev.click_count = effective_click_count;
        auto pr = js->dispatch_pointer_down(pd->node_id, ev);
        report_eval(pr, false);
        {
          auto ops = js->take_ops();
          core.apply(ops);
        }
        if (core.is_input_node(pd->node_id) && ev.button == 0) {
          core.clear_selection();
          if (js->focused_node() != pd->node_id) {
            report_eval(js->dispatch_focus(pd->node_id), false);
            auto fops = js->take_ops();
            core.apply(fops);
            core.set_focused_node(js->focused_node());
          }
          core.handle_input_pointer_down(
              pd->node_id, ev.x, ev.y, ev.shift, effective_click_count);
        } else if (js->pointer_capture_target(ev.pointer_id) == kInvalidNodeId) {
          if (ev.button == 0) core.set_node_pressed(pd->node_id, true);
          core.handle_pointer_down(pd->node_id, ev);
          if (core.is_selecting(ev.pointer_id) && core.is_input_node(js->focused_node())) {
            report_eval(js->blur_focused(), false);
            auto bops = js->take_ops();
            core.apply(bops);
            core.set_focused_node(js->focused_node());
          }
        } else if (ev.button == 0) {
          core.clear_selection();
        }
        needs_commit = true;
      } else if (auto* pm = std::get_if<CmdPointerMove>(&cmd)) {
        PointerEvent adjusted = translate_captured_pointer_event(core, *js, pm->node_id, pm->event);
        report_eval(js->dispatch_pointer_move(pm->node_id, adjusted), false);
        {
          auto ops = js->take_ops();
          core.apply(ops);
        }
        NodeId target = (js->pointer_capture_target(pm->event.pointer_id) != kInvalidNodeId)
                            ? js->pointer_capture_target(pm->event.pointer_id)
                            : pm->node_id;
        if (core.is_input_node(target)) {
          core.handle_input_pointer_move(target, adjusted.x, adjusted.y);
        }
        if (js->pointer_capture_target(pm->event.pointer_id) == kInvalidNodeId &&
            core.is_selecting(pm->event.pointer_id)) {
          core.handle_pointer_move(pm->node_id, pm->event);
        }
        needs_commit = true;
      } else if (auto* pu = std::get_if<CmdPointerUp>(&cmd)) {
        NodeId target = (js->pointer_capture_target(pu->event.pointer_id) != kInvalidNodeId)
                            ? js->pointer_capture_target(pu->event.pointer_id)
                            : pu->node_id;
        PointerEvent adjusted = translate_captured_pointer_event(core, *js, pu->node_id, pu->event);
        report_eval(js->dispatch_pointer_up(pu->node_id, adjusted), false);
        {
          auto ops = js->take_ops();
          core.apply(ops);
        }
        core.set_node_pressed(target, false);
        if (core.is_input_node(target)) {
          core.handle_input_pointer_up(target);
        }
        if (core.is_selecting(pu->event.pointer_id)) {
          core.handle_pointer_up(pu->node_id, pu->event);
        }
        needs_commit = true;
      } else if (auto* cm = std::get_if<CmdContextMenu>(&cmd)) {
        report_eval(js->dispatch_context_menu(cm->node_id, cm->event), false);
        needs_commit = true;
      } else if (auto* is = std::get_if<CmdInputScroll>(&cmd)) {
        core.handle_input_scroll(is->node_id, is->dx, is->dy);
        needs_commit = true;
      } else if (auto* ip = std::get_if<CmdImePreedit>(&cmd)) {
        NodeId target = (ip->node_id != kInvalidNodeId) ? ip->node_id : js->focused_node();
        core.handle_input_ime_preedit(target, ip->preedit, ip->cursor_bytes);
        needs_commit = true;
      } else if (auto* ic = std::get_if<CmdImeCommit>(&cmd)) {
        NodeId target = (ic->node_id != kInvalidNodeId) ? ic->node_id : js->focused_node();
        if (core.is_input_node(target)) {
          InputEditResult edit = core.handle_input_ime_commit(target, ic->text);
          if (edit.text_changed) {
            std::string txt = core.input_text(target).value_or("");
            js->sync_input_value(target, txt);
            report_eval(js->dispatch_change_text(target, txt), false);
          }
        }
        needs_commit = true;
      } else if (auto* pa = std::get_if<CmdInputPaste>(&cmd)) {
        if (pa->generation == runtime_gen && core.is_input_node(pa->node_id)) {
          bool prevent_default = false;
          if (core.input_has_on_paste(pa->node_id)) {
            PasteEvent pev;
            pev.has_text = pa->has_text;
            pev.has_image = pa->has_image;
            pev.text_length = static_cast<uint32_t>(pa->text.size());
            auto pr = js->dispatch_paste(pa->node_id, pev);
            report_eval(pr, false);
            prevent_default = !pr.ok || pr.default_prevented;
          }
          if (!prevent_default && pa->has_text && !pa->text.empty()) {
            InputEditResult edit = core.handle_input_paste(pa->node_id, pa->text);
            if (edit.text_changed) {
              std::string txt = core.input_text(pa->node_id).value_or("");
              js->sync_input_value(pa->node_id, txt);
              report_eval(js->dispatch_change_text(pa->node_id, txt), false);
            }
          }
          needs_commit = true;
        }
      } else if (auto* wb = std::get_if<CmdWindowBounds>(&cmd)) {
        report_eval(js->dispatch_window_bounds_change(wb->window_id, wb->bounds), false);
        needs_commit = true;
      } else if (auto* he = std::get_if<CmdHostEvent>(&cmd)) {
        report_eval(js->dispatch_host_event(he->module, he->event, he->payload), false);
        needs_commit = true;
      } else if (auto* ms = std::get_if<CmdMenuSelect>(&cmd)) {
        report_eval(js->dispatch_menu_select(ms->menu_id, ms->item_id), false);
        needs_commit = true;
      } else if (auto* mc = std::get_if<CmdMenuClose>(&cmd)) {
        report_eval(js->dispatch_menu_close(mc->menu_id), false);
        needs_commit = true;
      } else if (std::holds_alternative<CmdClearSelection>(cmd)) {
        core.clear_selection();
        needs_commit = true;
      } else if (auto* fd = std::get_if<CmdFileDrop>(&cmd)) {
        report_eval(js->dispatch_file_drop(fd->node_id, fd->event), false);
        needs_commit = true;
      } else if (auto* rsz = std::get_if<CmdResize>(&cmd)) {
        if (rsz->window_id == kRootNodeId) {
          env.window_size = rsz->size;
          js->set_env(env);
        }
        core.set_window_size(rsz->window_id, rsz->size);
        needs_commit = true;
      } else if (auto* cs = std::get_if<CmdColorScheme>(&cmd)) {
        env.color_scheme = cs->scheme;
        js->set_env(env);
        report_eval(js->drain_jobs(), false);
        needs_commit = true;
      } else if (auto* sf = std::get_if<CmdScaleFactor>(&cmd)) {
        env.scale_factor = sf->scale;
        core.set_scale_factor(sf->scale);
        js->set_env(env);
        report_eval(js->drain_jobs(), false);
        needs_commit = true;
      } else if (auto* sp = std::get_if<CmdSettlePromise>(&cmd)) {
        if (sp->generation == runtime_gen) {
          report_eval(js->settle_promise(sp->promise_id, sp->result), false);
          needs_commit = true;
        }
      } else if (auto* sdp = std::get_if<CmdSettleDesktopPromise>(&cmd)) {
        if (sdp->generation == runtime_gen) {
          report_eval(js->settle_desktop_promise(sdp->promise_id, sdp->result), false);
          needs_commit = true;
        }
      } else if (auto* sf = std::get_if<CmdSettleFetch>(&cmd)) {
        if (sf->generation == runtime_gen) {
          mock_fetch_cancels.erase(MockFetchKey{sf->generation, sf->promise_id});
          report_eval(js->settle_fetch(sf->promise_id, sf->response), false);
          needs_commit = true;
        }
      } else if (auto* fh = std::get_if<CmdFetchHeaders>(&cmd)) {
        if (fh->generation == runtime_gen) {
          report_eval(js->fetch_headers(fh->fetch_id, fh->head), false);
          needs_commit = true;
        }
      } else if (auto* fc = std::get_if<CmdFetchChunk>(&cmd)) {
        if (fc->generation == runtime_gen) {
          report_eval(js->fetch_chunk(fc->fetch_id, fc->chunk), false);
          needs_commit = true;
        }
      } else if (auto* fe = std::get_if<CmdFetchEnd>(&cmd)) {
        if (fe->generation == runtime_gen) {
          report_eval(js->fetch_end(fe->fetch_id, fe->error), false);
          needs_commit = true;
        }
      } else if (auto* we = std::get_if<CmdWsEvent>(&cmd)) {
        if (we->generation == runtime_gen) {
          report_eval(js->dispatch_ws_event(we->event), false);
          needs_commit = true;
        }
      }
    }

    if (should_exit) break;

    // Fire any due timers and coalesce into the same MountBatch!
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
      report_eval(js->fire_timer(tid), false);
      needs_commit = true;
    }

    if (needs_commit) {
      flush_commit();
    }
  }

  // Cancel & join all background network threads cleanly before returning!
  ws_manager.stop();
  curl_runner.stop();
  http_pool.stop();
}

}  // namespace cppsh
