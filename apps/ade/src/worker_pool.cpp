#include "worker_pool.hpp"

#include <algorithm>
#include <utility>

namespace cppsh::ade {

HostWorkerPool::HostWorkerPool(size_t max_threads)
    : max_threads_(std::max<size_t>(1, max_threads)) {}

HostWorkerPool::~HostWorkerPool() { shutdown(); }

void HostWorkerPool::enqueue(std::function<void()> task) {
  {
    std::lock_guard lock(mu_);
    if (!stopped_) {
      if (workers_.size() < max_threads_ && workers_.size() <= tasks_.size()) {
        try {
          workers_.emplace_back([this]() { worker_loop(); });
        } catch (...) {
          // If thread creation fails under resource pressure, run on caller below.
        }
      }
      if (!workers_.empty()) {
        tasks_.push_back(std::move(task));
        cv_.notify_one();
        return;
      }
    }
  }
  if (task) task();
}

void HostWorkerPool::worker_loop() {
  for (;;) {
    std::function<void()> task;
    {
      std::unique_lock lock(mu_);
      cv_.wait(lock, [this]() { return stopped_ || !tasks_.empty(); });
      if (stopped_) return;
      task = std::move(tasks_.front());
      tasks_.pop_front();
    }
    if (task) task();
  }
}

void HostWorkerPool::shutdown() {
  std::vector<std::thread> to_join;
  {
    std::lock_guard lock(mu_);
    if (stopped_) return;
    stopped_ = true;
    tasks_.clear();
    to_join.swap(workers_);
  }
  cv_.notify_all();
  for (auto& w : to_join) {
    if (w.joinable()) w.join();
  }
}

}  // namespace cppsh::ade
