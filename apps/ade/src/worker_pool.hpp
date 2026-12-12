#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace cppsh::ade {

// Bounded host worker pool shared by host/git, host/fs, and host/pike so
// blocking subprocesses, filesystem I/O, and daemon handshakes never run on
// the QuickJS Engine thread or the GTK main thread.
class HostWorkerPool {
 public:
  explicit HostWorkerPool(size_t max_threads = 4);
  ~HostWorkerPool();

  HostWorkerPool(const HostWorkerPool&) = delete;
  HostWorkerPool& operator=(const HostWorkerPool&) = delete;

  // Enqueues a task; after shutdown() the task runs inline so async callbacks settle.
  void enqueue(std::function<void()> task);
  void shutdown();

 private:
  void worker_loop();

  const size_t max_threads_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> tasks_;
  std::vector<std::thread> workers_;
  bool stopped_ = false;
};

}  // namespace cppsh::ade
