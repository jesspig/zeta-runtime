#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/executor.hpp"

using namespace zeta::runtime;
using namespace std::chrono_literals;

namespace {
struct Gate {
  std::mutex mu;
  std::condition_variable cv;
  bool open = false;
  bool entered = false;
  void enter() {
    { const std::lock_guard<std::mutex> lock(mu); entered = true; }
    cv.notify_all();
    std::unique_lock<std::mutex> lock(mu);
    cv.wait(lock, [&] { return open; });
  }
  bool wait_entered() {
    std::unique_lock<std::mutex> lock(mu);
    return cv.wait_for(lock, 10s, [&] { return entered; });
  }
  void release() {
    { const std::lock_guard<std::mutex> lock(mu); open = true; }
    cv.notify_all();
  }
};

template <typename T>
bool wait_status(TaskHandle<T>& h, TaskStatus want) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    if (h.status() == want) return true;
    std::this_thread::sleep_for(1ms);
  }
  return h.status() == want;
}
}  // namespace

int main() {
  // Basic completion and result delivery
  {
    ThreadPoolExecutor pool(2);
    auto h = pool.submit([](const CancellationToken& tok) {
      return tok.checkpoint() == CheckpointResult::Ok ? 41 : -1;
    });
    CHECK(wait_status(h, TaskStatus::Completed));
    CHECK_EQ(h.future().get(), 41);
    CHECK(!h.token().cancelled());
    CHECK(!h.cancel());  // too late: already completed
    CHECK_EQ(h.status(), TaskStatus::Completed);
    pool.shutdown();
    CHECK(pool.is_shutdown());
    CHECK_EQ(pool.pending_count(), std::size_t(0));
  }

  // Cancel before run: body never executes, queue drains, pool reusable
  {
    ThreadPoolExecutor pool(1);
    Gate gate;
    auto h1 = pool.submit([&](const CancellationToken&) { gate.enter(); return 1; });
    CHECK(gate.wait_entered());
    std::atomic<bool> ran{false};
    auto h2 = pool.submit([&](const CancellationToken&) { ran.store(true); return 2; });
    CHECK(h2.cancel());
    CHECK(!h2.cancel());  // idempotent: second request is a no-op
    CHECK(h2.token().cancelled());
    gate.release();
    CHECK(wait_status(h1, TaskStatus::Completed));
    CHECK(wait_status(h2, TaskStatus::Cancelled));
    CHECK(!ran.load());
    bool threw_cancelled = false;
    try { (void)h2.future().get(); } catch (const CancelledError&) { threw_cancelled = true; }
    CHECK(threw_cancelled);
    CHECK_EQ(pool.pending_count(), std::size_t(0));
    // Repeatable: the pool accepts and completes new work after cancellation
    auto h3 = pool.submit([](const CancellationToken&) { return 3; });
    CHECK(wait_status(h3, TaskStatus::Completed));
    CHECK_EQ(h3.future().get(), 3);
    pool.shutdown();
  }

  // Cancel while running: observed cooperatively at the checkpoint
  {
    ThreadPoolExecutor pool(1);
    Gate gate;
    std::atomic<int> observed{-1};
    auto h = pool.submit([&](const CancellationToken& tok) {
      gate.enter();
      const CheckpointResult r = tok.checkpoint();
      observed.store(r == CheckpointResult::Cancelled ? 1 : 0);
      return 7;
    });
    CHECK(gate.wait_entered());
    CHECK(h.cancel());
    gate.release();
    CHECK(wait_status(h, TaskStatus::Cancelled));
    CHECK_EQ(observed.load(), 1);
    // R17 unified outlet: cancelled tasks never deliver a value
    bool threw_cancelled = false;
    try { (void)h.future().get(); } catch (const CancelledError&) { threw_cancelled = true; }
    CHECK(threw_cancelled);
    pool.shutdown();
  }

  // R17: value returned after cancellation (no checkpoint) is discarded;
  // throwing CancelledError maps to Cancelled, not Failed
  {
    ThreadPoolExecutor pool(1);
    Gate gate;
    auto h = pool.submit([&](const CancellationToken&) { gate.enter(); return 7; });
    CHECK(gate.wait_entered());
    CHECK(h.cancel());
    gate.release();
    CHECK(wait_status(h, TaskStatus::Cancelled));
    bool threw = false;
    try { (void)h.future().get(); } catch (const CancelledError&) { threw = true; }
    CHECK(threw);
    auto h2 = pool.submit([](const CancellationToken&) -> int { throw CancelledError{}; });
    CHECK(wait_status(h2, TaskStatus::Cancelled));
    pool.shutdown();
  }

  // R17: shutdown cancels not-yet-started tasks (bodies never run)
  {
    ThreadPoolExecutor pool(1);
    Gate gate;
    auto h1 = pool.submit([&](const CancellationToken&) { gate.enter(); return 1; });
    CHECK(gate.wait_entered());
    std::atomic<bool> ran{false};
    auto h2 = pool.submit([&](const CancellationToken&) { ran.store(true); return 2; });
    std::thread shutdown_thread([&] { pool.shutdown(); });
    {
      const auto deadline = std::chrono::steady_clock::now() + 10s;
      while (!pool.is_shutdown() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
      }
      CHECK(pool.is_shutdown());
    }
    gate.release();
    shutdown_thread.join();
    CHECK(wait_status(h1, TaskStatus::Completed));
    CHECK(wait_status(h2, TaskStatus::Cancelled));
    CHECK(!ran.load());
    CHECK_EQ(pool.pending_count(), std::size_t(0));
  }

  // Standalone token checkpoint semantics
  {
    CancellationToken tok;
    CHECK_EQ(tok.checkpoint(), CheckpointResult::Ok);
    CHECK(tok.cancel());
    CHECK_EQ(tok.checkpoint(), CheckpointResult::Cancelled);
    CHECK(!tok.cancel());
    CHECK(tok.cancelled());
  }

  // Caller-owned token shared across submissions
  {
    ThreadPoolExecutor pool(1);
    Gate gate;
    CancellationToken shared;
    auto h1 = pool.submit([&](const CancellationToken&) { gate.enter(); return 1; }, shared);
    CHECK(gate.wait_entered());
    std::atomic<bool> ran{false};
    auto h2 = pool.submit([&](const CancellationToken&) { ran.store(true); return 2; }, shared);
    CHECK(shared.cancel());
    gate.release();
    CHECK(wait_status(h2, TaskStatus::Cancelled));
    CHECK(!ran.load());
    CHECK(h1.done());
    pool.shutdown();
  }

  // Task exception maps to Failed and propagates through the future
  {
    ThreadPoolExecutor pool(1);
    auto h = pool.submit([](const CancellationToken&) -> int { throw std::runtime_error("boom"); });
    CHECK(wait_status(h, TaskStatus::Failed));
    bool threw = false;
    try { (void)h.future().get(); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
    pool.shutdown();
  }

  // Submission after shutdown fails deterministically, no residual work
  {
    ThreadPoolExecutor pool(1);
    pool.shutdown();
    auto h = pool.submit([](const CancellationToken&) { return 1; });
    CHECK_EQ(h.status(), TaskStatus::Failed);
    CHECK_EQ(pool.pending_count(), std::size_t(0));
    pool.shutdown();  // second shutdown is a no-op
  }

  // Bulk completion across workers
  {
    ThreadPoolExecutor pool(4);
    std::vector<TaskHandle<int>> handles;
    for (int i = 0; i < 200; ++i) {
      handles.push_back(pool.submit([i](const CancellationToken&) { return i * 2; }));
    }
    long long sum = 0;
    for (auto& h : handles) {
      CHECK(wait_status(h, TaskStatus::Completed));
      sum += h.future().get();
    }
    CHECK_EQ(sum, 39800LL);
    CHECK_EQ(pool.pending_count(), std::size_t(0));
    pool.shutdown();
  }

  // Concurrent cancel race: many threads cancel the same running task
  {
    ThreadPoolExecutor pool(1);
    Gate gate;
    auto h = pool.submit([&](const CancellationToken& tok) {
      gate.enter();
      while (tok.checkpoint() == CheckpointResult::Ok) {
        std::this_thread::sleep_for(1ms);
      }
      return 5;
    });
    CHECK(gate.wait_entered());
    std::vector<std::thread> cancellers;
    for (int i = 0; i < 8; ++i) cancellers.emplace_back([&] { (void)h.cancel(); });
    gate.release();
    for (auto& t : cancellers) t.join();
    CHECK(wait_status(h, TaskStatus::Cancelled));
    CHECK(h.token().cancelled());
    CHECK_EQ(pool.pending_count(), std::size_t(0));
    pool.shutdown();
  }

  // Void tasks complete and report status
  {
    ThreadPoolExecutor pool(1);
    std::atomic<int> counter{0};
    auto h = pool.submit([&](const CancellationToken&) { counter.fetch_add(1); });
    CHECK(wait_status(h, TaskStatus::Completed));
    h.future().get();
    CHECK_EQ(counter.load(), 1);
    pool.shutdown();
  }

  return zrtest::finish();
}

