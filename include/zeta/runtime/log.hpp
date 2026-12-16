#pragma once

// Minimal structured log facade (IF-04). EXTENSION API (R22): the TS
// cordis/events surface has no log facade; this is a C++-side addition,
// not a translation of a TS module. Every record carries a level, a
// category, a message and structured Value fields; there is no bare
// free-form output path. Sinks are pluggable and thread-safe.

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "zeta/runtime/value.hpp"

namespace zeta::runtime {

enum class LogLevel { Trace = 0, Debug, Info, Warn, Error };

struct LogRecord {
  LogLevel level = LogLevel::Info;
  std::string category;
  std::string message;
  Value fields;  // object by convention from Logger::emit
};

class LogSink {
 public:
  virtual ~LogSink() = default;
  virtual void emit(const LogRecord& record) = 0;
};

class MemorySink : public LogSink {
 public:
  void emit(const LogRecord& record) override {
    const std::lock_guard<std::mutex> lock(mu_);
    records_.push_back(record);
  }
  std::vector<LogRecord> records() const {
    const std::lock_guard<std::mutex> lock(mu_);
    return records_;
  }
  std::size_t size() const {
    const std::lock_guard<std::mutex> lock(mu_);
    return records_.size();
  }
  void clear() {
    const std::lock_guard<std::mutex> lock(mu_);
    records_.clear();
  }

 private:
  mutable std::mutex mu_;
  std::vector<LogRecord> records_;
};

class StderrSink : public LogSink {
 public:
  void emit(const LogRecord& record) override;
};

class Logger {
 public:
  Logger();
  Logger(std::shared_ptr<LogSink> sink, LogLevel minimum_level);

  bool enabled(LogLevel level) const {
    return static_cast<int>(level) >= minimum_.load();
  }
  void set_minimum_level(LogLevel level) { minimum_.store(static_cast<int>(level)); }
  LogLevel minimum_level() const { return static_cast<LogLevel>(minimum_.load()); }
  void set_sink(std::shared_ptr<LogSink> sink) {
    const std::lock_guard<std::mutex> lock(mu_);
    sink_ = std::move(sink);
  }

  void emit(LogLevel level, std::string category, std::string message,
          Value fields = Value::object({}));
  void trace(std::string category, std::string message,
           Value fields = Value::object({})) {
    emit(LogLevel::Trace, std::move(category), std::move(message), std::move(fields));
  }
  void debug(std::string category, std::string message,
           Value fields = Value::object({})) {
    emit(LogLevel::Debug, std::move(category), std::move(message), std::move(fields));
  }
  void info(std::string category, std::string message,
           Value fields = Value::object({})) {
    emit(LogLevel::Info, std::move(category), std::move(message), std::move(fields));
  }
  void warn(std::string category, std::string message,
           Value fields = Value::object({})) {
    emit(LogLevel::Warn, std::move(category), std::move(message), std::move(fields));
  }
  void error(std::string category, std::string message,
             Value fields = Value::object({})) {
    emit(LogLevel::Error, std::move(category), std::move(message), std::move(fields));
  }

 private:
  mutable std::mutex mu_;
  std::shared_ptr<LogSink> sink_;
  std::atomic<int> minimum_ = static_cast<int>(LogLevel::Info);
};

Logger& default_logger();

inline const char* log_level_name(LogLevel level) {
  switch (level) {
    case LogLevel::Trace: return "trace";
    case LogLevel::Debug: return "debug";
    case LogLevel::Info: return "info";
    case LogLevel::Warn: return "warn";
    case LogLevel::Error: return "error";
  }
  return "unknown";
}

}  // namespace zeta::runtime

