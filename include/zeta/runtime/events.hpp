#pragma once

// Event bus with five dispatch modes (translation of TS events module,
// R8): emit (synchronous, registration order, errors to onError),
// parallel (all run, failures aggregated), serial (first non-skipped
// result wins), bail (first non-skipped result stops, boolean outcome),
// waterfall (next() transforms the payload; a second next() call is an
// error). Skipped results are undefined (std::nullopt), null, and false;
// 0 and "" are hits. Scope filtering: a dispatch without scope reaches
// every listener; a scoped dispatch reaches only same-scope listeners.
// When ctx_effect is set, on() registers the detach as a host effect so
// host unload detaches automatically. Registered deviation from TS:
// listeners are synchronous, so emit has no async-rejection outlet;
// onError receives synchronous throws only.

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "zeta/runtime/effect.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::runtime {

struct EventScope {
  std::uint64_t id = 0;
  bool operator==(const EventScope& o) const { return id == o.id; }
  bool operator!=(const EventScope& o) const { return id != o.id; }
};
EventScope make_event_scope();

using EventListener = std::function<std::optional<Value>(const Value&)>;
using WaterfallNext = std::function<void(const Value&)>;
using WaterfallListener =
    std::function<void(const Value&, const WaterfallNext&)>;

struct DispatchOptions {
  std::optional<EventScope> scope;
};
struct EventBusOptions {
  std::function<void(const EffectError&)> on_error;
  std::function<Disposer(Disposer)> ctx_effect;
};

struct SerialResult {
  std::optional<Value> value;
  std::optional<EffectError> error;
};
struct BailResult {
  bool bailed = false;
  std::optional<EffectError> error;
};
struct WaterfallResult {
  Value value;
  std::optional<EffectError> error;
};

class EventBus {
 public:
  explicit EventBus(EventBusOptions options = {});

  Disposer on(std::string name, EventListener listener, DispatchOptions options = {});
  Disposer on_waterfall(std::string name, WaterfallListener listener,
                        DispatchOptions options = {});
  void emit(const std::string& name, const Value& payload, DispatchOptions options = {});
  std::optional<EffectError> parallel(const std::string& name, const Value& payload,
                                      DispatchOptions options = {});
  SerialResult serial(const std::string& name, const Value& payload,
                      DispatchOptions options = {});
  BailResult bail(const std::string& name, const Value& payload,
                  DispatchOptions options = {});
  WaterfallResult waterfall(const std::string& name, const Value& payload,
                              DispatchOptions options = {});

 private:
  struct Entry {
    std::uint64_t id = 0;
    EventListener listener;
    WaterfallListener waterfall_listener;
    std::optional<EventScope> scope;
  };
  std::vector<Entry> matching(const std::string& name,
                              const DispatchOptions& options) const;
  Disposer add_entry(std::string name, Entry entry);

  EventBusOptions options_;
  mutable std::mutex mu_;
  std::map<std::string, std::vector<Entry>> listeners_;
  std::uint64_t next_id_ = 1;
};

std::shared_ptr<EventBus> create_event_bus(EventBusOptions options = {});

}  // namespace zeta::runtime

