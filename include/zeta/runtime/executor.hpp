#pragma once

// Thread pool executor with cooperative cancellation (IF-03). A task
// receives its CancellationToken and polls checkpoint(); cancelling a
// pending task prevents its body from running, cancelling a running
// task is observed at the next checkpoint. Cancellation is idempotent.
// There is no implicit preemption of uncooperative tasks.

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace zeta::runtime {

enum class TaskStatus { Pending, Running, Completed, Cancelled, Failed };
enum class CheckpointResult { Ok, Cancelled };

struct CancelledError : std::exception {
  const char* what() const noexcept override { return "task cancelled"; }
};

class CancellationToken {
 public:
  CancellationToken() : state_(std::make_shared<State>()) {}

  bool cancelled() const {
    const std::lock_guard<std::mutex> lock(state_->mu);
    return state_->cancelled;
  }
  CheckpointResult checkpoint() const {
    return cancelled() ? CheckpointResult::Cancelled : CheckpointResult::Ok;
  }
  // Requests cancellation. Returns true only for the first request.
  bool cancel() const {
    const std::lock_guard<std::mutex> lock(state_->mu);
    if (state_->cancelled) return false;
    state_->cancelled = true;
    return true;
  }

 private:
  struct State {
    std::mutex mu;
    bool cancelled = false;
  };
  std::shared_ptr<State> state_;
};

template <typename T>
class TaskHandle {
 public:
  TaskHandle(std::shared_future<T> future, CancellationToken token,
           std::shared_ptr<std::atomic<TaskStatus>> status)
      : future_(std::move(future)), token_(std::move(token)),
        status_(std::move(status)) {}

  std::shared_future<T>& future() { return future_; }
  const std::shared_future<T>& future() const { return future_; }
  const CancellationToken& token() const { return token_; }
  TaskStatus status() const { return status_->load(); }
  bool done() const {
    const TaskStatus s = status();
    return s == TaskStatus::Completed || s == TaskStatus::Cancelled ||
           s == TaskStatus::Failed;
  }
  // Requests cancellation through the shared token. Returns false when
  // the task already finished or cancellation was already requested.
  bool cancel() {
    if (done()) return false;
    return token_.cancel();
  }

 private:
  std::shared_future<T> future_;
  CancellationToken token_;
  std::shared_ptr<std::atomic<TaskStatus>> status_;
};

class ThreadPoolExecutor {
 public:
  explicit ThreadPoolExecutor(std::size_t workers = 0);
  ~ThreadPoolExecutor();
  ThreadPoolExecutor(const ThreadPoolExecutor&) = delete;
  ThreadPoolExecutor& operator=(const ThreadPoolExecutor&) = delete;

  template <typename F>
  auto submit(F&& fn) -> TaskHandle<std::invoke_result_t<F, CancellationToken>> {
    return submit_with_token(std::forward<F>(fn), CancellationToken{});
  }

  template <typename F>
  auto submit(F&& fn, CancellationToken token)
      -> TaskHandle<std::invoke_result_t<F, CancellationToken>> {
    return submit_with_token(std::forward<F>(fn), std::move(token));
  }

  void shutdown();
  bool is_shutdown() const { return shutdown_.load(); }
  std::size_t pending_count() const {
    const std::lock_guard<std::mutex> lock(mu_);
    return queue_.size();
  }
  std::size_t worker_count() const { return workers_.size(); }

 private:
  template <typename F>
  auto submit_with_token(F&& fn, CancellationToken token)
      -> TaskHandle<std::invoke_result_t<F, CancellationToken>> {
    using R = std::invoke_result_t<F, CancellationToken>;
    auto promise = std::make_shared<std::promise<R>>();
    std::shared_future<R> future = promise->get_future().share();
    auto status = std::make_shared<std::atomic<TaskStatus>>(TaskStatus::Pending);
    auto job = [promise, status, token, fn = std::forward<F>(fn), this]() mutable {
      if (token.cancelled()) {
        status->store(TaskStatus::Cancelled);
        promise->set_exception(std::make_exception_ptr(CancelledError{}));
        return;
      }
      status->store(TaskStatus::Running);
      try {
        if constexpr (std::is_void_v<R>) {
          fn(token);
          if (token.cancelled()) {
            status->store(TaskStatus::Cancelled);
        } else {
            status->store(TaskStatus::Completed);
          }
          promise->set_value();
        } else {
          R value = fn(token);
          status->store(token.cancelled() ? TaskStatus::Cancelled
                                          : TaskStatus::Completed);
          promise->set_value(std::move(value));
        }
      } catch (...) {
        status->store(TaskStatus::Failed);
        try { promise->set_exception(std::current_exception()); } catch (...) {}
      }
    };
    {
      const std::lock_guard<std::mutex> lock(mu_);
      if (shutdown_.load()) {
        status->store(TaskStatus::Failed);
        promise->set_exception(std::make_exception_ptr(
            std::runtime_error("executor is shut down")));
        return TaskHandle<R>(future, token, status);
      }
      queue_.push(std::move(job));
    }
    cv_.notify_one();
    return TaskHandle<R>(future, token, status);
  }

  void worker_loop();

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::queue<std::function<void()>> queue_;
  std::vector<std::thread> workers_;
  std::atomic<bool> shutdown_{false};
  bool joined_ = false;
};

}  // namespace zeta::runtime

