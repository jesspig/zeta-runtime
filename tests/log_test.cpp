#include <thread>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/log.hpp"

using namespace zeta::runtime;

int main() {
  // Structured records reach the sink with level, category and fields
  {
    auto sink = std::make_shared<MemorySink>();
    Logger logger(sink, LogLevel::Trace);
    logger.info("auth", "login ok", Value::object({{"user", Value::string("ada")}}));
    logger.warn("net", "slow");
    CHECK_EQ(sink->size(), std::size_t(2));
    const auto records = sink->records();
    CHECK_EQ(records[0].level, LogLevel::Info);
    CHECK_EQ(records[0].category, std::string("auth"));
    CHECK_EQ(records[0].message, std::string("login ok"));
    CHECK_EQ(*records[0].fields.find("user"), Value::string("ada"));
    CHECK(records[1].fields.is_object());
    CHECK_EQ(records[1].fields.size(), std::size_t(0));
  }

  // Minimum level filters lower severities
  {
    auto sink = std::make_shared<MemorySink>();
    Logger logger(sink, LogLevel::Warn);
    CHECK(!logger.enabled(LogLevel::Info));
    CHECK(logger.enabled(LogLevel::Warn));
    logger.debug("c", "dropped");
    logger.info("c", "dropped too");
    logger.error("c", "kept");
    CHECK_EQ(sink->size(), std::size_t(1));
    CHECK_EQ(sink->records()[0].level, LogLevel::Error);
    logger.set_minimum_level(LogLevel::Trace);
    logger.trace("c", "now kept");
    CHECK_EQ(sink->size(), std::size_t(2));
  }

  // Sink swapping redirects subsequent records
  {
    auto first = std::make_shared<MemorySink>();
    auto second = std::make_shared<MemorySink>();
    Logger logger(first, LogLevel::Trace);
    logger.info("c", "one");
    logger.set_sink(second);
    logger.info("c", "two");
    CHECK_EQ(first->size(), std::size_t(1));
    CHECK_EQ(second->size(), std::size_t(1));
    first->clear();
    CHECK_EQ(first->size(), std::size_t(0));
  }

  // Concurrent emits are lossless
  {
    auto sink = std::make_shared<MemorySink>();
    Logger logger(sink, LogLevel::Trace);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&logger] {
        for (int i = 0; i < 250; ++i) logger.info("bulk", "m");
      });
    }
    for (auto& th : threads) th.join();
    CHECK_EQ(sink->size(), std::size_t(1000));
  }

  // Level names are stable
  CHECK_EQ(std::string(log_level_name(LogLevel::Trace)), std::string("trace"));
  CHECK_EQ(std::string(log_level_name(LogLevel::Error)), std::string("error"));

  // Default logger exists and starts at Info or above
  CHECK(default_logger().minimum_level() >= LogLevel::Info);

  return zrtest::finish();
}

