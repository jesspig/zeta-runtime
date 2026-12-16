#include <stdexcept>
#include <string>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/events.hpp"

using namespace zeta::runtime;

int main() {
  // emit 同步按注册顺序派发
  {
    EventBus bus;
    std::vector<std::string> order;
    bus.on("test:ok", [&](const Value& v) { order.push_back("a:" + *v.as_string()); return std::optional<Value>{}; });
    bus.on("test:ok", [&](const Value& v) { order.push_back("b:" + *v.as_string()); return std::optional<Value>{}; });
    bus.emit("test:ok", Value::string("x"));
    CHECK((order == std::vector<std::string>{"a:x", "b:x"}));
  }

  // parallel 不短路且多错误聚合
  {
    EventBus bus;
    std::vector<std::string> order;
    bus.on("test:ok", [&](const Value&) -> std::optional<Value> { order.push_back("a"); throw std::runtime_error("first"); });
    bus.on("test:ok", [&](const Value&) -> std::optional<Value> { order.push_back("b"); throw std::runtime_error("second"); });
    auto err = bus.parallel("test:ok", Value::string("x"));
    CHECK(err.has_value());
    CHECK((order == std::vector<std::string>{"a", "b"}));
    if (err) {
      auto flat = flatten_effect_errors(*err);
      CHECK_EQ(flat.size(), std::size_t(2));
      if (flat.size() == 2) { CHECK_EQ(flat[0], std::string("first")); CHECK_EQ(flat[1], std::string("second")); }
    }
  }

  // parallel 无错误时返回空
  {
    EventBus bus;
    bus.on("test:ok", [](const Value&) { return std::optional<Value>{Value::i64(1)}; });
    CHECK(!bus.parallel("test:ok", Value::string("x")).has_value());
  }

  // serial 按序执行，首个非跳过结果提前返回（0 命中）
  {
    EventBus bus;
    std::vector<std::string> order;
    bus.on("test:ok", [&](const Value&) { order.push_back("a"); return std::optional<Value>{Value::boolean(false)}; });
    bus.on("test:ok", [&](const Value&) { order.push_back("b"); return std::optional<Value>{Value::i64(0)}; });
    bus.on("test:ok", [&](const Value&) { order.push_back("c"); return std::optional<Value>{Value::string("later")}; });
    auto result = bus.serial("test:ok", Value::string("x"));
    CHECK(!result.error.has_value());
    CHECK(result.value.has_value() && *result.value == Value::i64(0));
    CHECK((order == std::vector<std::string>{"a", "b"}));
  }

  // serial 全跳过时返回 undefined；null 跳过、空字符串命中
  {
    EventBus bus;
    bus.on("test:ok", [](const Value&) { return std::optional<Value>{Value::null()}; });
    bus.on("test:ok", [](const Value&) { return std::optional<Value>{}; });
    auto none = bus.serial("test:ok", Value::string("x"));
    CHECK(!none.value.has_value());
    CHECK(!none.error.has_value());
    EventBus bus2;
    bus2.on("test:ok", [](const Value&) { return std::optional<Value>{Value::string("")}; });
    auto empty = bus2.serial("test:ok", Value::string("x"));
    CHECK(empty.value.has_value() && *empty.value == Value::string(""));
  }

  // bail 在首个非跳过结果停止；0/空字符串均 bail
  {
    EventBus bus;
    std::vector<std::string> order;
    bus.on("test:ok", [&](const Value&) { order.push_back("a"); return std::optional<Value>{Value::boolean(false)}; });
    bus.on("test:ok", [&](const Value&) { order.push_back("b"); return std::optional<Value>{Value::null()}; });
    bus.on("test:ok", [&](const Value&) { order.push_back("c"); return std::optional<Value>{Value::i64(0)}; });
    auto result = bus.bail("test:ok", Value::string("x"));
    CHECK(result.bailed);
    CHECK(!result.error.has_value());
    CHECK((order == std::vector<std::string>{"a", "b", "c"}));
    EventBus bus2;
    bus2.on("test:ok", [](const Value&) { return std::optional<Value>{}; });
    bus2.on("test:ok", [](const Value&) { return std::optional<Value>{Value::string("")}; });
    CHECK(bus2.bail("test:ok", Value::string("x")).bailed);
    EventBus bus3;
    bus3.on("test:ok", [](const Value&) { return std::optional<Value>{Value::boolean(false)}; });
    CHECK(!bus3.bail("test:ok", Value::string("x")).bailed);
  }

  // waterfall 传递变换值；不调 next 不推进；重复 next 报错
  {
    EventBus bus;
    bus.on_waterfall("test:ok", [](const Value& v, const WaterfallNext& next) { next(Value::string(*v.as_string() + "-a")); });
    bus.on_waterfall("test:ok", [](const Value& v, const WaterfallNext& next) { next(Value::string(*v.as_string() + "-b")); });
    auto result = bus.waterfall("test:ok", Value::string("x"));
    CHECK(!result.error.has_value());
    CHECK_EQ(result.value, Value::string("x-a-b"));
    EventBus bus2;
    bus2.on_waterfall("test:ok", [](const Value&, const WaterfallNext&) {});
    bus2.on_waterfall("test:ok", [](const Value& v, const WaterfallNext& next) { next(Value::string(*v.as_string() + "-advanced")); });
    auto advanced = bus2.waterfall("test:ok", Value::string("base"));
    CHECK_EQ(advanced.value, Value::string("base-advanced"));
    EventBus bad;
    bad.on_waterfall("test:ok", [](const Value&, const WaterfallNext& next) { next(Value::string("once")); next(Value::string("twice")); });
    auto failed = bad.waterfall("test:ok", Value::string("x"));
    CHECK(failed.error.has_value());
    if (failed.error) CHECK(failed.error->message.find("next()") != std::string::npos);
  }

  // scope 过滤：无 scope 派发命中全部，带 scope 只命中同 scope
  {
    EventBus bus;
    const EventScope scope = make_event_scope();
    std::vector<std::string> order;
    bus.on("test:ok", [&](const Value&) { order.push_back("global"); return std::optional<Value>{}; });
    DispatchOptions scoped;
    scoped.scope = scope;
    bus.on("test:ok", [&](const Value&) { order.push_back("scoped"); return std::optional<Value>{}; }, scoped);
    bus.emit("test:ok", Value::string("x"), scoped);
    CHECK((order == std::vector<std::string>{"scoped"}));
    order.clear();
    bus.emit("test:ok", Value::string("x"));
    CHECK((order == std::vector<std::string>{"global", "scoped"}));
  }

  // emit 同步抛错交给 onError 且不中断后续 listener
  {
    std::vector<std::string> errors;
    std::vector<std::string> order;
    EventBusOptions options;
    options.on_error = [&](const EffectError& e) { errors.push_back(e.message); };
    EventBus bus(options);
    bus.on("err:test", [&](const Value&) -> std::optional<Value> { throw std::runtime_error("boom-sync"); });
    bus.on("err:test", [&](const Value&) { order.push_back("after"); return std::optional<Value>{}; });
    bus.emit("err:test", Value::string("x"));
    CHECK_EQ(errors.size(), std::size_t(1));
    if (!errors.empty()) CHECK_EQ(errors[0], std::string("boom-sync"));
    CHECK((order == std::vector<std::string>{"after"}));
  }

  // detach 返回值可手动注销；ctx.effect 绑定时宿主卸载自动注销
  {
    EventBus bus;
    std::vector<std::string> seen;
    auto detach = bus.on("test:ok", [&](const Value& v) { seen.push_back(*v.as_string()); return std::optional<Value>{}; });
    bus.emit("test:ok", Value::string("first"));
    (void)detach();
    bus.emit("test:ok", Value::string("second"));
    CHECK((seen == std::vector<std::string>{"first"}));
    auto host = create_effect_host("event-owner");
    EventBusOptions options;
    options.ctx_effect = [host](Disposer effect_disposer) {
      return host->effect([effect_disposer](EffectHost&) { return Effect::disposer(effect_disposer); });
    };
    EventBus bound(options);
    bound.on("test:ok", [&](const Value& v) { seen.push_back(*v.as_string()); return std::optional<Value>{}; });
    bound.emit("test:ok", Value::string("third"));
    auto unloaded = unload_host(*host);
    CHECK(!unloaded.has_value());
    bound.emit("test:ok", Value::string("fourth"));
    CHECK((seen == std::vector<std::string>{"first", "third"}));
  }

  return zrtest::finish();
}

