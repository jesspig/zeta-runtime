#include "zeta/runtime/events.hpp"

#include <algorithm>
#include <atomic>
#include <stdexcept>

namespace zeta::runtime {
namespace {
bool is_skipped(const std::optional<Value>& result) {
  if (!result.has_value()) return true;
  if (result->is_null()) return true;
  if (result->is_bool() && !*result->as_bool()) return true;
  return false;
}
struct CallOutcome {
  std::optional<Value> value;
  std::optional<EffectError> error;
};
CallOutcome call_listener(const EventListener& listener, const Value& payload) {
  CallOutcome out;
  try { out.value = listener(payload); }
  catch (const std::exception& e) { out.error = make_effect_error(e.what()); }
  catch (...) { out.error = make_effect_error("unknown error"); }
  return out;
}
std::optional<EffectError> call_waterfall(const WaterfallListener& listener,
                                          const Value& payload,
                                          const WaterfallNext& next) {
  try { listener(payload, next); return std::nullopt; }
  catch (const std::exception& e) { return make_effect_error(e.what()); }
  catch (...) { return make_effect_error("unknown error"); }
}
}  // namespace

EventScope make_event_scope() {
  static std::atomic<std::uint64_t> counter{0};
  EventScope scope;
  scope.id = counter.fetch_add(1) + 1;
  return scope;
}

EventBus::EventBus(EventBusOptions options) : options_(std::move(options)) {}

Disposer EventBus::add_entry(std::string name, Entry entry) {
  const std::uint64_t id = entry.id;
  {
    const std::lock_guard<std::mutex> lock(mu_);
    listeners_[name].push_back(std::move(entry));
  }
  Disposer detach = [this, name, id]() -> std::optional<EffectError> {
    const std::lock_guard<std::mutex> lock(mu_);
    const auto it = listeners_.find(name);
    if (it == listeners_.end()) return std::nullopt;
    auto& bucket = it->second;
    bucket.erase(std::remove_if(bucket.begin(), bucket.end(),
                                  [id](const Entry& e) { return e.id == id; }),
                 bucket.end());
    return std::nullopt;
  };
  if (options_.ctx_effect) return options_.ctx_effect(detach);
  return detach;
}

Disposer EventBus::on(std::string name, EventListener listener, DispatchOptions options) {
  Entry entry;
  {
    const std::lock_guard<std::mutex> lock(mu_);
    entry.id = next_id_++;
  }
  entry.listener = std::move(listener);
  entry.scope = options.scope;
  return add_entry(name, std::move(entry));
}
Disposer EventBus::on_waterfall(std::string name, WaterfallListener listener,
                                DispatchOptions options) {
  Entry entry;
  {
    const std::lock_guard<std::mutex> lock(mu_);
    entry.id = next_id_++;
  }
  entry.waterfall_listener = std::move(listener);
  entry.scope = options.scope;
  return add_entry(name, std::move(entry));
}

std::vector<EventBus::Entry> EventBus::matching(const std::string& name,
                                                const DispatchOptions& options) const {
  const std::lock_guard<std::mutex> lock(mu_);
  std::vector<Entry> out;
  const auto it = listeners_.find(name);
  if (it == listeners_.end()) return out;
  for (const auto& entry : it->second) {
    if (!options.scope.has_value() || entry.scope == options.scope) out.push_back(entry);
  }
  return out;
}

void EventBus::emit(const std::string& name, const Value& payload, DispatchOptions options) {
  for (const auto& entry : matching(name, options)) {
    if (!entry.listener) continue;
    auto outcome = call_listener(entry.listener, payload);
    if (outcome.error && options_.on_error) options_.on_error(*outcome.error);
  }
}

std::optional<EffectError> EventBus::parallel(const std::string& name, const Value& payload,
                                              DispatchOptions options) {
  std::vector<EffectError> errors;
  for (const auto& entry : matching(name, options)) {
    if (!entry.listener) continue;
    auto outcome = call_listener(entry.listener, payload);
    if (outcome.error) errors.push_back(std::move(*outcome.error));
  }
  if (!errors.empty()) return aggregate_effect_error(std::move(errors), "event " + name + " parallel 失败");
  return std::nullopt;
}

SerialResult EventBus::serial(const std::string& name, const Value& payload,
                              DispatchOptions options) {
  SerialResult result;
  for (const auto& entry : matching(name, options)) {
    if (!entry.listener) continue;
    auto outcome = call_listener(entry.listener, payload);
    if (outcome.error) { result.error = outcome.error; return result; }
    if (!is_skipped(outcome.value)) { result.value = outcome.value; return result; }
  }
  return result;
}

BailResult EventBus::bail(const std::string& name, const Value& payload,
                          DispatchOptions options) {
  BailResult result;
  for (const auto& entry : matching(name, options)) {
    if (!entry.listener) continue;
    auto outcome = call_listener(entry.listener, payload);
    if (outcome.error) { result.error = outcome.error; return result; }
    if (!is_skipped(outcome.value)) { result.bailed = true; return result; }
  }
  return result;
}

WaterfallResult EventBus::waterfall(const std::string& name, const Value& payload,
                                    DispatchOptions options) {
  WaterfallResult result;
  result.value = payload;
  for (const auto& entry : matching(name, options)) {
    bool advanced = false;
    const WaterfallNext next = [&advanced, &result](const Value& next_value) {
      if (advanced) throw std::runtime_error("waterfall next() 重复调用");
      advanced = true;
      result.value = next_value;
    };
    std::optional<EffectError> err;
    if (entry.waterfall_listener) err = call_waterfall(entry.waterfall_listener, result.value, next);
    else if (entry.listener) err = call_listener(entry.listener, result.value).error;
    if (err) { result.error = err; return result; }
  }
  return result;
}

std::shared_ptr<EventBus> create_event_bus(EventBusOptions options) {
  return std::make_shared<EventBus>(std::move(options));
}

}  // namespace zeta::runtime

