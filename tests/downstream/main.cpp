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
  Runtime rt;
  bool activated = false;
  FiberSpec spec;
  spec.name = "smoke";
  spec.requirements = {Requirement::present("go")};
  spec.on_activate = [&activated](FiberContext& ctx) {
    activated = ctx.effect("e", [] { return true; }, [] { return true; });
  };
  auto added = rt.add_fiber(std::move(spec));
  if (!added.ok()) return 4;
  rt.set_coeffect("go", Value::null());
  if (!activated) return 5;
  auto sink = std::make_shared<MemorySink>();
  Logger logger(sink, LogLevel::Trace);
  logger.info("smoke", "hello", Value::object({{"n", Value::i64(1)}}));
  if (sink->size() != 1) return 6;
  ThreadPoolExecutor pool(1);
  auto h = pool.submit([](const CancellationToken&) { return 6 * 7; });
  if (h.future().get() != 42) return 7;
  pool.shutdown();
  std::cout << "downstream-ok\n";
  return 0;
}

