#include "zeta/runtime/log.hpp"

#include <cstdio>

#include "zeta/runtime/json.hpp"

namespace zeta::runtime {
namespace {
std::mutex& stderr_mutex() {
  static std::mutex mu;
  return mu;
}
}  // namespace

void StderrSink::emit(const LogRecord& record) {
  std::string line;
  line.push_back(91);
  line += log_level_name(record.level);
  line += "] ";
  line += record.category;
  line += ": ";
  line += record.message;
  auto rendered = serialize_json(record.fields);
  if (rendered.ok() && record.fields.is_object() && !record.fields.as_object()->empty()) {
    line.push_back(32);
    line += *rendered.text;
  }
  line.push_back(10);
  const std::lock_guard<std::mutex> lock(stderr_mutex());
  std::fputs(line.c_str(), stderr);
  std::fflush(stderr);
}

Logger::Logger() : sink_(std::make_shared<StderrSink>()) {}

Logger::Logger(std::shared_ptr<LogSink> sink, LogLevel minimum_level)
    : sink_(std::move(sink)), minimum_(static_cast<int>(minimum_level)) {}

void Logger::emit(LogLevel level, std::string category, std::string message, Value fields) {
  if (!enabled(level)) return;
  std::shared_ptr<LogSink> sink;
  {
    const std::lock_guard<std::mutex> lock(mu_);
    sink = sink_;
  }
  if (!sink) return;
  const LogRecord record{level, std::move(category), std::move(message),
                         std::move(fields)};
  try {
    sink->emit(record);
  } catch (...) {
    // The facade never throws across its boundary.
  }
}

Logger& default_logger() {
  static Logger logger;
  return logger;
}

}  // namespace zeta::runtime

