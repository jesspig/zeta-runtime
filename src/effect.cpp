#include "zeta/runtime/effect.hpp"

#include <atomic>
#include <thread>

namespace zeta::runtime {
namespace {
struct ListIterator : EffectIterator {
  std::vector<Disposer> items;
  std::size_t index = 0;
  IteratorStep next() override {
    if (index >= items.size()) return IteratorStep{true, false, {}, std::nullopt};
    IteratorStep step;
    step.value = items[index++];
    return step;
  }
};
struct SingleIterator : EffectIterator {
  Disposer fn;
  bool used = false;
  IteratorStep next() override {
    if (used) return IteratorStep{true, false, {}, std::nullopt};
    used = true;
    IteratorStep step;
    step.value = fn;
    return step;
  }
};
struct PromiseIterator : EffectIterator {
  std::function<Disposer()> resolve;
  bool used = false;
  IteratorStep next() override {
    if (used) return IteratorStep{true, false, {}, std::nullopt};
    used = true;
    IteratorStep step;
    try {
      step.value = resolve ? resolve() : noop_disposer();
    } catch (const std::exception& e) {
      step.error = make_effect_error(e.what());
    } catch (...) {
      step.error = make_effect_error("unknown error");
    }
    return step;
  }
};
struct LambdaIterator : EffectIterator {
  std::function<IteratorStep()> next_fn;
  std::function<std::optional<EffectError>()> close_fn;
  bool closed = false;
  IteratorStep next() override {
    if (!next_fn) return IteratorStep{true, false, {}, std::nullopt};
    return next_fn();
  }
  std::optional<EffectError> close() override {
    if (closed) return std::nullopt;
    closed = true;
    if (close_fn) return close_fn();
    return std::nullopt;
  }
};
std::mutex& active_observer_mutex() {
  static std::mutex mu;
  return mu;
}
EffectObserver*& active_observer_slot() {
  static EffectObserver* slot = nullptr;
  return slot;
}
void emit_effect(EffectObserver* observer, std::shared_ptr<EffectMeta> meta) {
  if (!observer) return;
  try { observer->emit(std::move(meta)); } catch (...) {}
}
}  // namespace

EffectError make_effect_error(std::string message) {
  EffectError e;
  e.message = std::move(message);
  return e;
}

EffectError aggregate_effect_error(std::vector<EffectError> errors, std::string message) {
  EffectError e;
  e.message = std::move(message);
  e.children = std::move(errors);
  return e;
}

std::vector<std::string> flatten_effect_errors(const EffectError& error) {
  if (error.children.empty()) return {error.message};
  std::vector<std::string> out;
  for (const auto& child : error.children) {
    auto flat = flatten_effect_errors(child);
    out.insert(out.end(), flat.begin(), flat.end());
  }
  return out;
}

Disposer noop_disposer() {
  return [] { return std::optional<EffectError>{}; };
}

Disposer compose_dispose(std::vector<Disposer> disposers) {
  return [disposers = std::move(disposers)]() mutable -> std::optional<EffectError> {
    std::vector<EffectError> errors;
    for (auto& dispose : disposers) {
      try {
        if (dispose) {
          if (auto err = dispose()) errors.push_back(std::move(*err));
        }
      } catch (const std::exception& e) {
        errors.push_back(make_effect_error(e.what()));
      } catch (...) {
        errors.push_back(make_effect_error("unknown error"));
      }
    }
    if (!errors.empty()) {
      return aggregate_effect_error(std::move(errors), "effect teardown 失败");
    }
    return std::nullopt;
  };
}

std::shared_ptr<EffectIterator> make_lambda_iterator(
    std::function<IteratorStep()> next_fn,
    std::function<std::optional<EffectError>()> close_fn) {
  auto it = std::make_shared<LambdaIterator>();
  it->next_fn = std::move(next_fn);
  it->close_fn = std::move(close_fn);
  return it;
}

std::shared_ptr<EffectIterator> Effect::to_iterator() const {
  switch (kind_) {
    case Kind::DisposerSingle: {
      auto it = std::make_shared<SingleIterator>();
      it->fn = single_;
      return it;
    }
    case Kind::IterableList: {
      auto it = std::make_shared<ListIterator>();
      it->items = list_;
      return it;
    }
    case Kind::Iterator:
      return iter_ ? iter_ : std::make_shared<ListIterator>();
    case Kind::PromiseFn: {
      auto it = std::make_shared<PromiseIterator>();
      it->resolve = promise_;
      return it;
    }
  }
  return std::make_shared<ListIterator>();
}

ExecuteResult execute_effect(const Effect& effect,
                             const std::function<bool()>& guard) {
  ExecuteResult result;
  auto iterator = effect.to_iterator();
  Disposer inverse = noop_disposer();
  bool completed = false;
  bool closed = false;
  const auto close = [&]() -> std::optional<EffectError> {
    if (closed) return std::nullopt;
    closed = true;
    try { return iterator->close(); } catch (const std::exception& e) {
      return make_effect_error(e.what());
    } catch (...) { return make_effect_error("unknown error"); }
  };
  std::optional<EffectError> failure;
  try {
    while (guard && guard()) {
      IteratorStep step = iterator->next();
      if (step.error) { failure = step.error; break; }
      if (step.pending) continue;
      if (step.value) inverse = compose_dispose({step.value, inverse});
      if (step.done) { completed = true; break; }
    }
  } catch (const std::exception& e) {
    failure = make_effect_error(e.what());
  } catch (...) {
    failure = make_effect_error("unknown error");
  }
  if (failure) {
    std::vector<EffectError> errors{*failure};
    if (auto err = inverse()) errors.push_back(std::move(*err));
    if (auto err = close()) errors.push_back(std::move(*err));
    if (errors.size() == 1) result.error = errors[0];
    else result.error = aggregate_effect_error(std::move(errors), "effect 迭代失败且清理失败");
    return result;
  }
  if (!completed) {
    if (auto err = close()) { result.error = err; return result; }
  }
  result.inverse = inverse;
  return result;
}

ExecuteFn default_execute_fn() {
  return [](const Effect& eff, const std::function<bool()>& guard) {
    return execute_effect(eff, guard);
  };
}

EffectObserver* active_effect_observer() {
  const std::lock_guard<std::mutex> lock(active_observer_mutex());
  return active_observer_slot();
}

Disposer set_active_effect_observer(EffectObserver* observer) {
  EffectObserver* previous = nullptr;
  {
    const std::lock_guard<std::mutex> lock(active_observer_mutex());
    previous = active_observer_slot();
    active_observer_slot() = observer;
  }
  return [previous] {
    const std::lock_guard<std::mutex> lock(active_observer_mutex());
    active_observer_slot() = previous;
    return std::optional<EffectError>{};
  };
}

EffectHost::EffectHost(std::string uid, EffectObserver* observer)
    : uid_(std::move(uid)), observer_(observer) {
  meta_ = std::make_shared<EffectMeta>();
  meta_->label = uid_;
  if (observer_) meta_->run_id = observer_->run_id();
  meta_->fiber_uid = uid_;
}

Disposer EffectHost::effect(std::function<Effect(EffectHost&)> callback,
                            std::optional<std::string> label) {
  EffectObserver* observer = observer_ ? observer_ : active_effect_observer();
  const auto parent = parent_effect_;
  auto meta = std::make_shared<EffectMeta>();
  meta->label = label.has_value() ? *label : uid_;
  if (observer) meta->run_id = observer->run_id();
  meta->fiber_uid = uid_;
  (parent ? parent->children : meta_->children).push_back(meta);
  const auto previous_parent = parent_effect_;
  parent_effect_ = meta;
  Effect source;
  try {
    source = callback(*this);
  } catch (...) {
    parent_effect_ = previous_parent;
    throw;
  }
  parent_effect_ = previous_parent;
  if (observer && !parent) emit_effect(observer, meta);
  auto armed = std::make_shared<std::atomic<bool>>(true);
  ExecuteResult executed = execute_effect(source, [armed] { return armed->load(); });
  auto state = std::make_shared<ExecuteResult>(std::move(executed));
  Disposer dispose = [armed, state]() -> std::optional<EffectError> {
    if (!armed->exchange(false)) return std::nullopt;
    if (state->error) return state->error;
    if (state->inverse && *state->inverse) return (*state->inverse)();
    return std::nullopt;
  };
  effects_.push_back(dispose);
  dispose_ = compose_dispose({dispose, dispose_});
  return dispose;
}

std::shared_ptr<EffectHost> create_effect_host(std::string uid, EffectObserver* observer) {
  return std::make_shared<EffectHost>(std::move(uid), observer);
}

std::optional<EffectError> unload_host(EffectHost& host) {
  std::vector<Disposer> pending(host.effects_.rbegin(), host.effects_.rend());
  host.effects_.clear();
  host.dispose_ = noop_disposer();
  std::vector<std::optional<EffectError>> results(pending.size());
  std::vector<std::thread> threads;
  threads.reserve(pending.size());
  for (std::size_t i = 0; i < pending.size(); ++i) {
    threads.emplace_back([&pending, &results, i] {
      try {
        if (pending[i]) results[i] = pending[i]();
      } catch (const std::exception& e) {
        results[i] = make_effect_error(e.what());
      } catch (...) {
        results[i] = make_effect_error("unknown error");
      }
    });
  }
  for (auto& t : threads) t.join();
  std::vector<EffectError> errors;
  for (auto& r : results) if (r) errors.push_back(std::move(*r));
  if (!errors.empty()) {
    return aggregate_effect_error(std::move(errors), "fiber effect teardown 失败");
  }
  return std::nullopt;
}

}  // namespace zeta::runtime

