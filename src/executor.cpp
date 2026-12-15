#include "zeta/runtime/executor.hpp"

#include <algorithm>

namespace zeta::runtime {

ThreadPoolExecutor::ThreadPoolExecutor(std::size_t workers) {
  std::size_t count = workers;
  if (count == 0) {
    const unsigned hc = std::thread::hardware_concurrency();
    count = hc == 0 ? std::size_t(1) : std::size_t(hc);
  }
  workers_.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    workers_.emplace_back([this] { worker_loop(); });
  }
}

ThreadPoolExecutor::~ThreadPoolExecutor() { shutdown(); }

void ThreadPoolExecutor::worker_loop() {
  while (true) {
    std::function<void()> job;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this] { return shutdown_.load() || !queue_.empty(); });
      if (queue_.empty()) {
        if (shutdown_.load()) return;
        continue;
      }
      job = std::move(queue_.front());
      queue_.pop();
    }
    job();
  }
}

void ThreadPoolExecutor::shutdown() {
  std::vector<std::thread> threads;
  {
    const std::lock_guard<std::mutex> lock(mu_);
    if (joined_) return;
    joined_ = true;
    shutdown_.store(true);
    threads.swap(workers_);
  }
  cv_.notify_all();
  const std::thread::id self = std::this_thread::get_id();
  for (auto& t : threads) {
    if (!t.joinable()) continue;
    if (t.get_id() == self) t.detach();
    else t.join();
  }
}

}  // namespace zeta::runtime

