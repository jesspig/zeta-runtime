#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/fiber.hpp"

using namespace zeta::runtime;
using namespace std::chrono_literals;

namespace {
using Kind = LifecycleState::Kind;
FiberSpec base_spec(const std::string& uid) { FiberSpec s; s.uid = uid; return s; }
bool err_contains(const std::optional<EffectError>& err, const std::string& needle) {
  if (!err) return false;
  for (const auto& msg : flatten_effect_errors(*err)) if (msg.find(needle) != std::string::npos) return true;
  return false;
}
struct DivertState {
  Fiber* fiber = nullptr;
  bool* divert = nullptr;
  bool* reached_second = nullptr;
  bool* closed_flag = nullptr;
  std::vector<std::string>* log = nullptr;
};
struct DivertIter : EffectIterator {
  std::shared_ptr<DivertState> st;
  int step = 0;
  IteratorStep next() override {
    ++step;
    IteratorStep s;
    if (step == 1) { s.value = [st = st] { st->log->push_back("d1"); return std::optional<EffectError>{}; }; return s; }
    if (step == 2) {
      if (*st->divert) st->fiber->invalidate_target();
      s.value = [st = st] { st->log->push_back("d2"); return std::optional<EffectError>{}; };
      return s;
    }
    *st->reached_second = true;
    s.done = true;
    return s;
  }
  std::optional<EffectError> close() override { *st->closed_flag = true; return std::nullopt; }
};
}  // namespace

int main() {
  const auto dep = make_key("dep");
  const auto svc = make_key("svc");

  // 六态：初始 PENDING，refresh 期间可观察 LOADING，完成后 ACTIVE 且 inertia 归零
  {
    FiberSystem sys;
    std::shared_ptr<Fiber> fiber;
    bool saw_loading = false;
    int applies = 0;
    auto spec = base_spec("f1");
    spec.apply = [&](FiberContext&, const std::optional<Value>&) {
      ++applies;
      saw_loading = fiber && fiber->kind() == Kind::Loading;
      return Effect::noop();
    };
    auto created = sys.create(spec);
    CHECK(created.ok());
    fiber = created.fiber;
    CHECK_EQ(fiber->kind(), Kind::Pending);
    CHECK(!fiber->refresh().has_value());
    CHECK_EQ(fiber->kind(), Kind::Active);
    CHECK(saw_loading);
    CHECK_EQ(applies, 1);
    CHECK(!fiber->inertia_active());
    // sameView 无变化：再次 refresh 不重跑 apply
    CHECK(!fiber->refresh().has_value());
    CHECK_EQ(applies, 1);
  }

  // 依赖链与 provider 撤回：base.remove 后 provider/consumer 回 PENDING 且无 guard 诊断
  {
    FiberSystem sys;
    auto base_spec1 = base_spec("base"); base_spec1.provide = {dep};
    auto prov_spec = base_spec("provider"); prov_spec.inject = {dep}; prov_spec.provide = {svc};
    auto cons_spec = base_spec("consumer"); cons_spec.inject = {svc};
    auto base = sys.create(base_spec1).fiber;
    auto provider = sys.create(prov_spec).fiber;
    auto consumer = sys.create(cons_spec).fiber;
    CHECK(!base->refresh().has_value());
    CHECK(!provider->refresh().has_value());
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(provider->kind(), Kind::Active);
    CHECK_EQ(consumer->kind(), Kind::Active);
    CHECK(!base->remove().has_value());
    CHECK_EQ(base->kind(), Kind::Disposed);
    CHECK_EQ(provider->kind(), Kind::Pending);
    CHECK_EQ(consumer->kind(), Kind::Pending);
    CHECK(sys.diagnostics().empty());
  }

  // FAILED 不自动重试，update 才恢复；revision 与 config 透传
  {
    FiberSystem sys;
    bool fails = true;
    int applies = 0;
    std::optional<Value> seen_config;
    auto spec = base_spec("f4");
    spec.apply = [&](FiberContext&, const std::optional<Value>& config) {
      ++applies;
      seen_config = config;
      if (fails) throw std::runtime_error("boom");
      return Effect::noop();
    };
    auto fiber = sys.create(spec).fiber;
    CHECK(!fiber->refresh().has_value());
    CHECK_EQ(fiber->kind(), Kind::Failed);
    CHECK(fiber->state().error.find("boom") != std::string::npos);
    CHECK(!fiber->refresh().has_value());
    CHECK_EQ(fiber->kind(), Kind::Failed);
    CHECK_EQ(applies, 1);
    fails = false;
    CHECK(!fiber->update().has_value());
    CHECK_EQ(fiber->kind(), Kind::Active);
    CHECK_EQ(applies, 2);
    CHECK_EQ(fiber->revision(), std::uint64_t(1));
    CHECK(!fiber->update(Value::i64(5)).has_value());
    CHECK(seen_config.has_value() && *seen_config == Value::i64(5));
    CHECK_EQ(fiber->revision(), std::uint64_t(2));
  }

  // DISPOSED 终态：remove 后不可刷新，系统注册表回收
  {
    FiberSystem sys;
    auto fiber = sys.create(base_spec("f5")).fiber;
    CHECK(!fiber->refresh().has_value());
    CHECK_EQ(sys.fibers_size(), std::size_t(1));
    CHECK(!fiber->remove().has_value());
    CHECK_EQ(fiber->kind(), Kind::Disposed);
    CHECK_EQ(sys.fibers_size(), std::size_t(0));
    CHECK(!fiber->refresh().has_value());
    CHECK_EQ(fiber->kind(), Kind::Disposed);
    CHECK(!fiber->remove().has_value());
  }

  // create 不自动激活（R12）；自提供被 viewFor 排除
  {
    FiberSystem sys;
    auto provider_spec = base_spec("p"); provider_spec.provide = {svc};
    auto provider = sys.create(provider_spec).fiber;
    CHECK(!provider->refresh().has_value());
    auto cons_spec = base_spec("c"); cons_spec.inject = {svc};
    auto consumer = sys.create(cons_spec).fiber;
    CHECK_EQ(consumer->kind(), Kind::Pending);
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(consumer->kind(), Kind::Active);
    const auto self_key = make_key("selfsvc");
    auto self_spec = base_spec("self"); self_spec.inject = {self_key}; self_spec.provide = {self_key};
    auto self_fiber = sys.create(self_spec).fiber;
    CHECK(!self_fiber->refresh().has_value());
    CHECK_EQ(self_fiber->kind(), Kind::Pending);
    CHECK(sys.provider_of(self_key, "self", sys.default_realm()) == nullptr);
    // providerOf 只返回 ACTIVE 提供者；自提供纤维恒 PENDING 故为空
    CHECK(sys.provider_of(self_key, "", sys.default_realm()) == nullptr);
    CHECK(sys.provider_of(svc, "", sys.default_realm()) == provider.get());
    CHECK(sys.provider_of(svc, provider->uid(), sys.default_realm()) == nullptr);
  }

  // PROVIDER_DUPLICATE 与 autoProvide 默认值/values 覆盖/generation
  {
    FiberSystem sys;
    auto p1_spec = base_spec("p1"); p1_spec.provide = {svc};
    auto p1 = sys.create(p1_spec).fiber;
    CHECK(!p1->refresh().has_value());
    const auto committed = sys.committed_for(svc, sys.default_realm());
    CHECK(committed != nullptr);
    if (committed) {
      CHECK_EQ(committed->value, Value::string("svc"));
      CHECK_EQ(committed->generation, std::uint64_t(1));
    }
    CHECK_EQ(sys.revision_of(svc, sys.default_realm()), std::uint64_t(1));
    auto p2_spec = base_spec("p2"); p2_spec.provide = {svc};
    auto dup = sys.create(p2_spec);
    CHECK(!dup.ok());
    CHECK(err_contains(dup.error, "PROVIDER_DUPLICATE"));
    auto manual = sys.claim(svc, sys.default_realm(), Value::string("x"), p1.get());
    CHECK(!manual.ok());
    CHECK(!p1->remove().has_value());
    auto manual2 = sys.claim(svc, sys.default_realm(), Value::string("x"), p1.get());
    CHECK(manual2.ok());
    CHECK_EQ(sys.revision_of(svc, sys.default_realm()), std::uint64_t(2));
    if (manual2.binding) sys.release(manual2.binding);
    // values 覆盖默认 key.name
    const auto svc2 = make_key("svc2");
    auto p3_spec = base_spec("p3"); p3_spec.provide = {svc2}; p3_spec.values[svc2.symbol] = Value::string("custom");
    auto p3 = sys.create(p3_spec).fiber;
    CHECK(!p3->refresh().has_value());
    const auto c3 = sys.committed_for(svc2, sys.default_realm());
    CHECK(c3 != nullptr);
    if (c3) CHECK_EQ(c3->value, Value::string("custom"));
  }

  // check 门禁决定需求满足（无值相等比较，R15）
  {
    FiberSystem sys;
    bool valid = false;
    auto p_spec = base_spec("p"); p_spec.provide = {svc};
    p_spec.checks[svc.symbol] = [&] { return valid; };
    auto provider = sys.create(p_spec).fiber;
    CHECK(!provider->refresh().has_value());
    CHECK_EQ(provider->kind(), Kind::Active);
    auto c_spec = base_spec("c"); c_spec.inject = {svc};
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(consumer->kind(), Kind::Pending);
    valid = true;
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(consumer->kind(), Kind::Active);
  }

  // dependents 同步登记/撤回与 Impl.check 动态失效（G02/G03）
  {
    FiberSystem sys;
    auto p_spec = base_spec("provider"); p_spec.provide = {svc};
    auto c_spec = base_spec("consumer"); c_spec.inject = {svc};
    auto provider = sys.create(p_spec).fiber;
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!provider->refresh().has_value());
    CHECK(!consumer->refresh().has_value());
    CHECK(consumer->target().has_value());
    auto impl = consumer->target() ? view_get(*consumer->target(), svc) : nullptr;
    CHECK(impl != nullptr);
    if (impl) {
      CHECK(impl->dependents && impl->dependents->count("consumer"));
      CHECK(impl->check && impl->check());
    }
    CHECK_EQ(provider->dependents_count(), std::size_t(1));
    CHECK(!consumer->remove().has_value());
    if (impl) CHECK(impl->dependents && impl->dependents->empty());
    CHECK_EQ(provider->dependents_count(), std::size_t(0));
    CHECK(!provider->remove().has_value());
    if (impl) CHECK(impl->check && !impl->check());
  }

  // ctx.effect 多逆在 unload 时全部执行（unloadHost 并发，次数断言）
  {
    FiberSystem sys;
    std::atomic<int> disposed_count{0};
    auto p_spec = base_spec("provider"); p_spec.provide = {dep};
    auto provider = sys.create(p_spec).fiber;
    auto c_spec = base_spec("consumer"); c_spec.inject = {dep};
    c_spec.apply = [&](FiberContext& ctx, const std::optional<Value>&) {
      ctx.effect([&](FiberContext&) {
        return Effect::disposer([&] { disposed_count.fetch_add(1); return std::optional<EffectError>{}; });
      });
      ctx.effect([&](FiberContext&) {
        return Effect::disposer([&] { disposed_count.fetch_add(1); return std::optional<EffectError>{}; });
      });
      return Effect::noop();
    };
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!provider->refresh().has_value());
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(consumer->kind(), Kind::Active);
    CHECK(!provider->remove().has_value());
    CHECK_EQ(consumer->kind(), Kind::Pending);
    CHECK_EQ(disposed_count.load(), 2);
  }

  // G06 L-Divert：迭代中 target 失效 -> guard 停迭代并 close，最终 PENDING 不再达第二 yield 后代码
  {
    FiberSystem sys;
    auto p_spec = base_spec("provider-A"); p_spec.provide = {svc};
    auto provider_a = sys.create(p_spec).fiber;
    CHECK(!provider_a->refresh().has_value());
    std::shared_ptr<Fiber> fiber;
    bool should_divert = false;
    bool reached_second = false;
    bool iter_closed = false;
    std::atomic<int> old_dispose_kind{0};
    std::vector<std::string> log;
    auto spec = base_spec("diverter");
    spec.inject = {svc};
    spec.apply = [&](FiberContext&, const std::optional<Value>&) {
      auto iter = std::make_shared<DivertIter>();
      iter->st = std::make_shared<DivertState>();
      iter->st->fiber = fiber.get();
      iter->st->divert = &should_divert;
      iter->st->reached_second = &reached_second;
      iter->st->closed_flag = &iter_closed;
      iter->st->log = &log;
      return Effect::iterator(iter);
    };
    auto created = sys.create(spec);
    fiber = created.fiber;
    CHECK(!fiber->refresh().has_value());
    CHECK_EQ(fiber->kind(), Kind::Active);
    CHECK(reached_second);
    should_divert = true;
    reached_second = false;
    iter_closed = false;
    log.clear();
    CHECK(!fiber->update().has_value());
    CHECK_EQ(fiber->kind(), Kind::Pending);
    CHECK(!reached_second);
    CHECK(iter_closed);
    (void)old_dispose_kind;
  }

  // 组件尚未返回时，根读取仍能访问当前提供的绑定。
  {
    FiberSystem sys;
    auto source = base_spec("published");
    source.provide = {svc};
    auto provider = sys.create(source).fiber;
    CHECK(!provider->refresh());
    std::promise<void> entered, release;
    auto gate = release.get_future();
    auto sink = base_spec("blocked");
    sink.inject = {svc};
    sink.apply = [&](FiberContext&, const auto&) {
      entered.set_value();
      gate.wait();
      return Effect::noop();
    };
    auto consumer = sys.create(sink).fiber;
    auto load = std::async(std::launch::async, [&] { return consumer->refresh(); });
    CHECK(entered.get_future().wait_for(2s) == std::future_status::ready);
    auto read = std::async(std::launch::async, [&] {
      auto impl = sys.committed_for(svc, sys.default_realm());
      return impl && impl->check() && impl->value == Value::string(svc.name);
    });
    CHECK(read.wait_for(1s) == std::future_status::ready);
    release.set_value();
    CHECK(read.get());
    CHECK(!load.get());
  }

  // 尚未提交的首轮异步加载不占用 guard，重载期间保留旧视图。
  {
    FiberSystem sys;
    auto source = base_spec("changing");
    source.provide = {svc};
    source.auto_provide = false;
    source.config = Value::i64(1);
    source.apply = [&](FiberContext& ctx, const auto& config) {
      CHECK(ctx.provide(svc, *config).ok());
      return Effect::noop();
    };
    auto provider = sys.create(source).fiber;
    CHECK(!provider->refresh());
    std::promise<void> entered, release;
    auto gate = release.get_future();
    std::vector<Value> reads;
    auto sink = base_spec("loading");
    sink.inject = {svc};
    sink.async_apply = [&](FiberContext& ctx, const auto&) {
      reads.push_back(ctx.get(svc));
      if (reads.size() == 1) {
        std::promise<Effect> first;
        first.set_value(Effect::noop());
        return first.get_future();
      }
      return std::async(std::launch::async, [&] {
        entered.set_value();
        gate.wait();
        reads.push_back(ctx.get(svc));
        return Effect::noop();
      });
    };
    auto consumer = sys.create(sink).fiber;
    CHECK(!consumer->refresh());
    CHECK_EQ(consumer->kind(), Kind::Loading);
    CHECK_EQ(provider->dependents_count(), 0u);
    CHECK(!provider->update(Value::i64(2)));
    CHECK(entered.get_future().wait_for(2s) == std::future_status::ready);
    CHECK_EQ(consumer->kind(), Kind::Loading);
    CHECK_EQ(sys.committed_for(svc, sys.default_realm())->value, Value::i64(2));
    CHECK(sys.diagnostics().empty());
    CHECK(err_contains(sys.drain(5).error, "FIBER_DRAIN_TIMEOUT"));
    release.set_value();
    CHECK(sys.drain().ok());
    CHECK((reads == std::vector<Value>{Value::i64(1), Value::i64(1), Value::i64(1)}));
    CHECK_EQ(consumer->kind(), Kind::Active);
    CHECK_EQ(provider->dependents_count(), 1u);
    CHECK_EQ(view_get(consumer->state().committed, svc)->value, Value::i64(2));
  }

  // 加载尚未完成时移除，仍需执行返回的清理并上报错误。
  {
    FiberSystem sys;
    std::promise<Effect> completion;
    auto spec = base_spec("cancel-load");
    spec.async_apply = [&](FiberContext&, const auto&) { return completion.get_future(); };
    auto fiber = sys.create(spec).fiber;
    CHECK(!fiber->refresh());
    CHECK(!fiber->remove());
    int disposed = 0;
    completion.set_value(Effect::disposer([&]() -> std::optional<EffectError> {
      ++disposed;
      return make_effect_error("late-dispose");
    }));
    CHECK(err_contains(sys.drain().error, "late-dispose"));
    CHECK_EQ(disposed, 1);
    CHECK_EQ(fiber->kind(), Kind::Disposed);
    CHECK_EQ(sys.fibers_size(), 0u);
  }

  // 加载中的更新按到达顺序执行，每一轮完成后才能启动下一轮。
  {
    FiberSystem sys;
    auto spec = base_spec("queued-updates");
    spec.config = Value::i64(1);
    std::vector<Value> applied;
    spec.async_apply = [&](FiberContext&, const auto& config) {
      applied.push_back(*config);
      std::promise<Effect> result;
      result.set_value(Effect::noop());
      return result.get_future();
    };
    auto fiber = sys.create(spec).fiber;
    CHECK(!fiber->refresh());
    CHECK(!fiber->update(Value::i64(2)));
    CHECK(!fiber->update(Value::i64(3)));
    CHECK(sys.drain().ok());
    CHECK((applied == std::vector<Value>{Value::i64(1), Value::i64(2), Value::i64(3)}));
    CHECK_EQ(fiber->revision(), 2u);
  }

  // guard 超时诊断：provider update 时 consumer 未去活 -> 记录诊断并有界完成
  {
    FiberSystemOptions options;
    options.guard_timeout_ms = 30;
    FiberSystem sys(options);
    auto p_spec = base_spec("t03-provider"); p_spec.provide = {svc};
    auto c_spec = base_spec("t03-consumer"); c_spec.inject = {svc};
    auto provider = sys.create(p_spec).fiber;
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!provider->refresh().has_value());
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(provider->kind(), Kind::Active);
    const auto started = std::chrono::steady_clock::now();
    CHECK(!provider->update().has_value());
    const auto elapsed = std::chrono::steady_clock::now() - started;
    CHECK(elapsed < 400ms);
    const auto diags = sys.diagnostics();
    CHECK_EQ(diags.size(), std::size_t(1));
    if (!diags.empty()) {
      CHECK_EQ(diags[0].uid, std::string("t03-provider"));
      CHECK_EQ(diags[0].waited_ms, std::uint64_t(30));
      CHECK(diags[0].dependents.size() == 1 && diags[0].dependents[0] == "t03-consumer");
    }
    auto drained = sys.drain(1000);
    CHECK(err_contains(drained.error, "FIBER_GUARD_TIMEOUT"));
    (void)consumer;
  }

  // 父子 fiber 树：父 update 退役旧子，父 remove 子树全 DISPOSED，逆各一次
  {
    FiberSystem sys;
    std::vector<std::string> calls;
    std::vector<std::shared_ptr<Fiber>> children;
    int generation = 0;
    std::shared_ptr<Fiber> parent;
    auto parent_spec = base_spec("t03-parent");
    parent_spec.apply = [&](FiberContext&, const std::optional<Value>&) {
      const int current = ++generation;
      FiberSpec child_spec = base_spec("t03-child-" + std::to_string(current));
      child_spec.parent = parent.get();
      child_spec.apply = [&calls, current](FiberContext&, const std::optional<Value>&) {
        return Effect::disposer([&calls, current] {
          calls.push_back("child-" + std::to_string(current) + "-dispose");
          return std::optional<EffectError>{};
        });
      };
      auto created = sys.create(child_spec);
      if (created.fiber) children.push_back(created.fiber);
      return Effect::noop();
    };
    auto created_parent = sys.create(parent_spec);
    parent = created_parent.fiber;
    CHECK(!parent->refresh().has_value());
    CHECK_EQ(children.size(), std::size_t(1));
    CHECK(!children[0]->refresh().has_value());
    CHECK_EQ(children[0]->kind(), Kind::Active);
    CHECK(!parent->update().has_value());
    CHECK((calls == std::vector<std::string>{"child-1-dispose"}));
    CHECK_EQ(children[0]->kind(), Kind::Disposed);
    CHECK_EQ(children.size(), std::size_t(2));
    CHECK(!children[1]->refresh().has_value());
    CHECK_EQ(children[1]->kind(), Kind::Active);
    CHECK(!parent->remove().has_value());
    CHECK((calls == std::vector<std::string>{"child-1-dispose", "child-2-dispose"}));
    CHECK_EQ(children[1]->kind(), Kind::Disposed);
    CHECK_EQ(parent->kind(), Kind::Disposed);
  }

  // target 变化时先 dispose 旧 apply 再跑新 apply（经 provider update 重供）
  {
    FiberSystemOptions options;
    options.guard_timeout_ms = 30;
    FiberSystem sys(options);
    std::vector<std::string> provider_events;
    std::vector<std::string> consumer_events;
    int p_counter = 0;
    int c_counter = 0;
    auto p_spec = base_spec("t03-target-provider");
    p_spec.provide = {svc};
    p_spec.auto_provide = false;
    p_spec.apply = [&](FiberContext& ctx, const std::optional<Value>&) {
      const int current = ++p_counter;
      provider_events.push_back("apply-" + std::to_string(current));
      (void)ctx.provide(svc, Value::string("v" + std::to_string(current)));
      return Effect::disposer([&provider_events, current] {
        provider_events.push_back("dispose-" + std::to_string(current));
        return std::optional<EffectError>{};
      });
    };
    auto c_spec = base_spec("t03-target-consumer");
    c_spec.inject = {svc};
    c_spec.apply = [&](FiberContext&, const std::optional<Value>&) {
      const int current = ++c_counter;
      consumer_events.push_back("apply-" + std::to_string(current));
      return Effect::disposer([&consumer_events, current] {
        consumer_events.push_back("dispose-" + std::to_string(current));
        return std::optional<EffectError>{};
      });
    };
    auto provider = sys.create(p_spec).fiber;
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!provider->refresh().has_value());
    CHECK(!consumer->refresh().has_value());
    CHECK((consumer_events == std::vector<std::string>{"apply-1"}));
    CHECK(!provider->update().has_value());
    CHECK((consumer_events == std::vector<std::string>{"apply-1", "dispose-1", "apply-2"}));
    CHECK_EQ(consumer->kind(), Kind::Active);
    CHECK((provider_events == std::vector<std::string>{"apply-1", "dispose-1", "apply-2"}));
  }

  // FiberContext 面：get/set/provide/effect 与 strict 未声明失败进 FAILED
  {
    FiberSystem sys;
    auto p_spec = base_spec("ctx-provider"); p_spec.provide = {dep};
    p_spec.values[dep.symbol] = Value::string("dep-value");
    auto provider = sys.create(p_spec).fiber;
    CHECK(!provider->refresh().has_value());
    const auto extra = make_key("extra");
    const auto local_key = make_key("local");
    std::string seen_dep;
    bool seen_local = false;
    bool provided_ok = false;
    bool effect_disposed = false;
    auto c_spec = base_spec("ctx-consumer"); c_spec.inject = {dep};
    c_spec.apply = [&](FiberContext& ctx, const std::optional<Value>&) {
      seen_dep = *ctx.get(dep).as_string();
      (void)ctx.set(local_key, Value::i64(42));
      seen_local = ctx.get_optional(local_key).has_value();
      provided_ok = ctx.provide(extra, Value::string("extra-v")).ok();
      ctx.effect([&](FiberContext&) {
        return Effect::disposer([&] { effect_disposed = true; return std::optional<EffectError>{}; });
      });
      return Effect::noop();
    };
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(consumer->kind(), Kind::Active);
    CHECK_EQ(seen_dep, std::string("dep-value"));
    CHECK(seen_local);
    CHECK(provided_ok);
    const auto extra_impl = sys.committed_for(extra, sys.default_realm());
    CHECK(extra_impl != nullptr);
    if (extra_impl) CHECK_EQ(extra_impl->value, Value::string("extra-v"));
    CHECK(!consumer->remove().has_value());
    CHECK(effect_disposed);
    // strict get 未声明键 -> FAILED 且错误含 UNDECLARED_ACCESS
    const auto alien = make_key("alien");
    auto bad_spec = base_spec("ctx-bad");
    bad_spec.apply = [&](FiberContext& ctx, const std::optional<Value>&) {
      (void)ctx.get(alien);
      return Effect::noop();
    };
    auto bad = sys.create(bad_spec).fiber;
    CHECK(!bad->refresh().has_value());
    CHECK_EQ(bad->kind(), Kind::Failed);
    CHECK(bad->state().error.find("UNDECLARED_ACCESS") != std::string::npos);
  }

  // track/drain 错误轨道：通知触发的转换失败经 drain 聚合上报
  {
    FiberSystem sys;
    auto p_spec = base_spec("drain-provider"); p_spec.provide = {dep};
    auto c_spec = base_spec("drain-consumer"); c_spec.inject = {dep};
    c_spec.apply = [](FiberContext&, const std::optional<Value>&) {
      return Effect::disposer([] {
        return std::optional<EffectError>{make_effect_error("consumer-dispose-boom")};
      });
    };
    auto provider = sys.create(p_spec).fiber;
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!provider->refresh().has_value());
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(consumer->kind(), Kind::Active);
    CHECK(!provider->remove().has_value());
    CHECK_EQ(consumer->kind(), Kind::Pending);
    auto drained = sys.drain(1000);
    CHECK(!drained.ok());
    CHECK(err_contains(drained.error, "consumer-dispose-boom"));
  }

  // disposeRealm 只清理目标 realm（T-13）
  {
    FiberSystem sys;
    const Realm realm_a = make_realm("fiber-realm-a");
    const Realm realm_b = make_realm("fiber-realm-b");
    auto pa_spec = base_spec("realm-a-provider"); pa_spec.provide = {svc}; pa_spec.realm = realm_a;
    pa_spec.values[svc.symbol] = Value::string("a");
    auto pb_spec = base_spec("realm-b-provider"); pb_spec.provide = {svc}; pb_spec.realm = realm_b;
    pb_spec.values[svc.symbol] = Value::string("b");
    auto provider_a = sys.create(pa_spec).fiber;
    auto provider_b = sys.create(pb_spec).fiber;
    CHECK(!provider_a->refresh().has_value());
    CHECK(!provider_b->refresh().has_value());
    const auto ca = sys.committed_for(svc, realm_a);
    CHECK(ca != nullptr);
    if (ca) CHECK_EQ(ca->value, Value::string("a"));
    sys.dispose_realm(realm_a);
    CHECK(sys.committed_for(svc, realm_a) == nullptr);
    const auto cb = sys.committed_for(svc, realm_b);
    CHECK(cb != nullptr);
    if (cb) CHECK_EQ(cb->value, Value::string("b"));
    auto c_spec = base_spec("realm-b-consumer"); c_spec.inject = {svc}; c_spec.realm = realm_b;
    auto consumer = sys.create(c_spec).fiber;
    CHECK(!consumer->refresh().has_value());
    CHECK_EQ(consumer->kind(), Kind::Active);
    CHECK(!provider_a->remove().has_value());
    CHECK(!provider_b->remove().has_value());
    CHECK(!consumer->remove().has_value());
    CHECK_EQ(sys.fibers_size(), std::size_t(0));
  }

  return zrtest::finish();
}

