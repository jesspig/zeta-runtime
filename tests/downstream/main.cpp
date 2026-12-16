#include <iostream>
#include <string>

#include "zeta/runtime/runtime.hpp"

using namespace zeta::runtime;

int main() {
  auto parsed = parse_json("{\"k\":[1,true]}");
  if (!parsed.ok()) return 1;
  auto rendered = serialize_json(*parsed.value);
  if (!rendered.ok() || *rendered.text != "{\"k\":[1,true]}") return 2;
  if (string_width("\xe4\xb8\xad").columns != 2) return 3;
  FiberSystem sys;
  const auto svc = make_key("svc");
  auto p_spec = FiberSpec{};
  p_spec.uid = "provider";
  p_spec.provide = {svc};
  auto provider = sys.create(p_spec);
  if (!provider.ok()) return 4;
  if (provider.fiber->refresh().has_value()) return 5;
  bool activated = false;
  auto c_spec = FiberSpec{};
  c_spec.uid = "consumer";
  c_spec.inject = {svc};
  c_spec.apply = [&](FiberContext& ctx, const std::optional<Value>&) {
    activated = ctx.get(svc) == Value::string("svc");
    return Effect::noop();
  };
  auto consumer = sys.create(c_spec);
  if (!consumer.ok()) return 6;
  if (consumer.fiber->refresh().has_value()) return 7;
  if (!activated) return 8;
  auto sink = std::make_shared<MemorySink>();
  Logger logger(sink, LogLevel::Trace);
  logger.info("smoke", "hello", Value::object({{"n", Value::i64(1)}}));
  if (sink->size() != 1) return 9;
  ThreadPoolExecutor pool(1);
  auto h = pool.submit([](const CancellationToken&) { return 6 * 7; });
  if (h.future().get() != 42) return 10;
  pool.shutdown();
  std::cout << "downstream-ok\n";
  return 0;
}

