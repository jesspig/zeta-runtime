#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/effect.hpp"

#include <thread>

using namespace zeta::runtime;
using namespace std::chrono_literals;

namespace {
Disposer rec(std::vector<std::string>& log, const char* label) {
  return [&log, label] { log.push_back(label); return std::optional<EffectError>{}; };
}
struct CountingObserver : EffectObserver {
  std::vector<std::shared_ptr<EffectMeta>> seen;
  mutable std::mutex mu;
  bool throw_on_emit = false;
  std::optional<std::string> run_id() const override { return std::string("run-1"); }
  void emit(std::shared_ptr<EffectMeta> meta) override {
    if (throw_on_emit) throw 42;
    const std::lock_guard<std::mutex> lock(mu);
    seen.push_back(std::move(meta));
  }
};
}  // namespace

int main() {
  // 单个 effect 内逆按 LIFO [3,2,1]（TS effect.spec [3,2,1]）
  {
    std::vector<std::string> order;
    auto host = create_effect_host("f-lifo");
    host->effect([&](EffectHost&) {
      return Effect::iterable({rec(order, "1"), rec(order, "2"), rec(order, "3")});
    });
    auto err = host->current_dispose()();
    CHECK(!err.has_value());
    CHECK((order == std::vector<std::string>{"3", "2", "1"}));
  }

  // host 级多 effect 经 unloadHost 并发执行、全部命中
  {
    auto host = create_effect_host("f-fiber");
    std::mutex mu;
    std::set<int> done;
    std::atomic<int> arrived{0};
    std::atomic<bool> overlapped{false};
    for (int n = 1; n <= 3; ++n) {
      host->effect([&, n](EffectHost&) {
        return Effect::disposer([&, n] {
          arrived.fetch_add(1);
          const auto deadline = std::chrono::steady_clock::now() + 3s;
          while (arrived.load() < 3 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
          }
          if (arrived.load() >= 3) overlapped.store(true);
          const std::lock_guard<std::mutex> lock(mu);
          done.insert(n);
          return std::optional<EffectError>{};
        });
      });
    }
    auto err = unload_host(*host);
    CHECK(!err.has_value());
    CHECK((done == std::set<int>{1, 2, 3}));
    CHECK(overlapped.load());  // 必须并发：串行执行会等不到 3
    CHECK(host->effects().empty());
  }

  // 二次 dispose 不重复执行逆
  {
    int calls = 0;
    auto host = create_effect_host("f-once");
    auto dispose = host->effect([&](EffectHost&) {
      return Effect::disposer([&] { ++calls; return std::optional<EffectError>{}; });
    });
    CHECK(!dispose().has_value());
    CHECK(!dispose().has_value());
    CHECK_EQ(calls, 1);
  }

  // guard 为 false 时停止迭代且只回收已 yield 的逆；checks 计数对齐 TS
  {
    std::vector<std::string> order;
    int checks = 0;
    auto result = execute_effect(
        Effect::iterable({rec(order, "1"), rec(order, "2"), rec(order, "3" )}),
        [&] { return ++checks <= 2; });
    CHECK(result.ok());
    CHECK(result.inverse.has_value());
    if (result.inverse) CHECK(!(*result.inverse)().has_value());
    CHECK((order == std::vector<std::string>{"2", "1"}));
    CHECK_EQ(checks, 3);
  }

  // exact disposer 身份：底层 disposer 各调用一次、逆序
  {
    std::vector<std::string> order;
    auto result = execute_effect(Effect::iterable({rec(order, "inner"), rec(order, "outer")}),
                                   [] { return true; });
    CHECK(result.ok());
    if (result.inverse) (void)(*result.inverse)();
    CHECK((order == std::vector<std::string>{"outer", "inner"}));
  }

  // 迭代中途抛错：回收已 yield 的逆并保留原始错误（TS effect.cleanup.spec）
  {
    int disposed = 0;
    int step = 0;
    auto iter = make_lambda_iterator([&]() -> IteratorStep {
      ++step;
      IteratorStep s;
      if (step == 1) { s.value = [&] { ++disposed; return std::optional<EffectError>{}; }; return s; }
      s.error = make_effect_error("boom");
      return s;
    });
    auto result = execute_effect(Effect::iterator(iter), [] { return true; });
    CHECK(!result.ok());
    CHECK_EQ(disposed, 1);
    if (result.error) CHECK_EQ(result.error->message, std::string("boom"));
  }

  // composeDispose 收集全部错误为聚合错误且不短路
  {
    std::vector<std::string> order;
    auto composed = compose_dispose({
        [&] { order.push_back("a"); return std::optional<EffectError>{make_effect_error("e1")}; },
        rec(order, "b"),
        [&] { order.push_back("c"); return std::optional<EffectError>{make_effect_error("e2")}; },
    });
    auto err = composed();
    CHECK(err.has_value());
    CHECK((order == std::vector<std::string>{"a", "b", "c"}));
    if (err) {
      auto flat = flatten_effect_errors(*err);
      CHECK_EQ(flat.size(), std::size_t(2));
    }
  }

  // promise effect 解析为单个 disposer；解析抛错成为执行错误
  {
    std::vector<std::string> order;
    auto ok = execute_effect(Effect::promise([&] { return rec(order, "p"); }), [] { return true; });
    CHECK(ok.ok());
    if (ok.inverse) (void)(*ok.inverse)();
    CHECK((order == std::vector<std::string>{"p"}));
    auto bad = execute_effect(Effect::promise([]() -> Disposer { throw std::runtime_error("nope"); }), [] { return true; });
    CHECK(!bad.ok());
    if (bad.error) CHECK_EQ(bad.error->message, std::string("nope"));
  }

  // async stepper：pending 步重复回到 guard；guard 转假后 close 只调一次
  {
    int calls = 0;
    int closes = 0;
    auto iter = make_lambda_iterator(
        [&]() -> IteratorStep {
          ++calls;
          IteratorStep s;
          if (calls <= 2) { s.pending = true; return s; }
          s.done = true;
          return s;
        },
        [&]() -> std::optional<EffectError> { ++closes; return std::nullopt; });
    auto result = execute_effect(Effect::iterator(iter), [] { return true; });
    CHECK(result.ok());
    CHECK_EQ(calls, 3);
    CHECK_EQ(closes, 0);  // 正常完成不 close
    int calls2 = 0;
    int closes2 = 0;
    auto iter2 = make_lambda_iterator(
        [&]() -> IteratorStep { ++calls2; IteratorStep s; s.pending = true; return s; },
        [&]() -> std::optional<EffectError> { ++closes2; return std::nullopt; });
    int guards = 0;
    auto diverted = execute_effect(Effect::iterator(iter2), [&] { return ++guards <= 2; });
    CHECK(diverted.ok());
    CHECK_EQ(calls2, 2);
    CHECK_EQ(closes2, 1);
  }

  // observer 只收顶层 meta，嵌套 effect 记为其 children；runId 透传
  {
    CountingObserver observer;
    auto host = create_effect_host("obs-host", &observer);
    host->effect([&](EffectHost& h) {
      h.effect([](EffectHost&) { return Effect::noop(); }, std::string("inner"));
      return Effect::noop();
    }, std::string("outer"));
    CHECK_EQ(observer.seen.size(), std::size_t(1));
    if (!observer.seen.empty()) {
      CHECK_EQ(observer.seen[0]->label, std::string("outer"));
      CHECK(observer.seen[0]->run_id.has_value() && *observer.seen[0]->run_id == "run-1");
      CHECK_EQ(observer.seen[0]->children.size(), std::size_t(1));
      if (!observer.seen[0]->children.empty()) {
        CHECK_EQ(observer.seen[0]->children[0]->label, std::string("inner"));
      }
    }
  }

  // observer emit 抛错被吞，effect 注册不受影响
  {
    CountingObserver observer;
    observer.throw_on_emit = true;
    auto host = create_effect_host("obs-throw", &observer);
    bool ran = false;
    host->effect([&](EffectHost&) { ran = true; return Effect::noop(); });
    CHECK(ran);
    CHECK_EQ(host->effects().size(), std::size_t(1));
  }

  // 全局 active observer 与恢复器
  {
    CountingObserver observer;
    auto restore = set_active_effect_observer(&observer);
    auto host = create_effect_host("obs-global");
    host->effect([](EffectHost&) { return Effect::noop(); });
    CHECK_EQ(observer.seen.size(), std::size_t(1));
    (void)restore();
    CHECK(active_effect_observer() == nullptr);
    host->effect([](EffectHost&) { return Effect::noop(); });
    CHECK_EQ(observer.seen.size(), std::size_t(1));
  }

  return zrtest::finish();
}

