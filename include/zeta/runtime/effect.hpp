#pragma once

// Effect execution model (translation of the TS effect module, R2/R3/R16):
// an Effect is a Disposer, an Iterable of disposers, a Promise of one
// disposer, or an AsyncIterable of disposers. execute() pulls the effect
// iterator one step at a time while guard() holds; each yielded disposer
// is composed onto the inverse stack (LIFO). When guard turns false the
// iterator is closed via its return() hook and only the already-yielded
// inverses are kept. Iteration failures first run the accumulated
// inverse, then close, aggregating every error. C++ execution is
// synchronous: promise/async steps are pull-based stepper iterators
// whose pending steps re-check the guard, so no event loop is needed.
// Ownership: yielded disposers must own their captures; the iterator
// object itself may be destroyed once execute() returns (unlike JS GC).

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace zeta::runtime {

struct EffectError {
  std::string message;
  std::vector<EffectError> children;
  bool empty() const { return message.empty() && children.empty(); }
};

EffectError make_effect_error(std::string message);
EffectError aggregate_effect_error(std::vector<EffectError> errors, std::string message);
std::vector<std::string> flatten_effect_errors(const EffectError& error);

using Disposer = std::function<std::optional<EffectError>()>;
Disposer noop_disposer();
Disposer compose_dispose(std::vector<Disposer> disposers);

struct IteratorStep {
  bool done = false;
  bool pending = false;
  Disposer value;
  std::optional<EffectError> error;
};

class EffectIterator {
 public:
  virtual ~EffectIterator() = default;
  virtual IteratorStep next() = 0;
  virtual std::optional<EffectError> close() { return std::nullopt; }
};

std::shared_ptr<EffectIterator> make_lambda_iterator(
    std::function<IteratorStep()> next_fn,
    std::function<std::optional<EffectError>()> close_fn = {});

class Effect {
 public:
  enum class Kind { DisposerSingle, IterableList, Iterator, PromiseFn };

  static Effect disposer(Disposer fn) {
    Effect e; e.kind_ = Kind::DisposerSingle; e.single_ = std::move(fn); return e;
  }
  static Effect iterable(std::vector<Disposer> items) {
    Effect e; e.kind_ = Kind::IterableList; e.list_ = std::move(items); return e;
  }
  static Effect iterator(std::shared_ptr<EffectIterator> iter) {
    Effect e; e.kind_ = Kind::Iterator; e.iter_ = std::move(iter); return e;
  }
  static Effect promise(std::function<Disposer()> resolve) {
    Effect e; e.kind_ = Kind::PromiseFn; e.promise_ = std::move(resolve); return e;
  }
  static Effect noop() { return disposer(noop_disposer()); }

  Kind kind() const { return kind_; }
  std::shared_ptr<EffectIterator> to_iterator() const;

 private:
  Kind kind_ = Kind::DisposerSingle;
  Disposer single_ = noop_disposer();
  std::vector<Disposer> list_;
  std::shared_ptr<EffectIterator> iter_;
  std::function<Disposer()> promise_;
};

struct ExecuteResult {
  std::optional<Disposer> inverse;
  std::optional<EffectError> error;
  bool ok() const { return !error.has_value(); }
};

ExecuteResult execute_effect(const Effect& effect,
                             const std::function<bool()>& guard);

using ExecuteFn = std::function<ExecuteResult(const Effect&,
                                              const std::function<bool()>&)>;
ExecuteFn default_execute_fn();

struct EffectMeta {
  std::string label;
  std::optional<std::string> run_id;
  std::optional<std::string> fiber_uid;
  std::vector<std::shared_ptr<EffectMeta>> children;
};

class EffectObserver {
 public:
  virtual ~EffectObserver() = default;
  virtual std::optional<std::string> run_id() const { return std::nullopt; }
  virtual void emit(std::shared_ptr<EffectMeta> meta) = 0;
};

EffectObserver* active_effect_observer();
Disposer set_active_effect_observer(EffectObserver* observer);

class EffectHost {
 public:
  explicit EffectHost(std::string uid, EffectObserver* observer = nullptr);

  const std::string& uid() const { return uid_; }
  EffectObserver* observer() const { return observer_; }
  std::shared_ptr<EffectMeta> meta() const { return meta_; }
  const std::vector<Disposer>& effects() const { return effects_; }
  // Raw registration (used for child-fiber removal hooks, TS host.effects push).
  void add_raw_disposer(Disposer disposer) { effects_.push_back(std::move(disposer)); }
  Disposer current_dispose() const { return dispose_; }

  // Registers callback effect on this host (TS effect(host, cb, label)).
  // The callback receives this host; nested effect() calls during the
  // callback attach their meta as children of this call meta. Throws
  // from the callback propagate to the caller.
  Disposer effect(std::function<Effect(EffectHost&)> callback,
                  std::optional<std::string> label = std::nullopt);

 private:
  friend std::optional<EffectError> unload_host(EffectHost& host);
  std::string uid_;
  EffectObserver* observer_ = nullptr;
  std::shared_ptr<EffectMeta> meta_;
  std::shared_ptr<EffectMeta> parent_effect_;
  std::vector<Disposer> effects_;
  Disposer dispose_ = noop_disposer();
};

std::shared_ptr<EffectHost> create_effect_host(std::string uid,
                                               EffectObserver* observer = nullptr);

;// Runs every registered host effect concurrently (allSettled), in
// reverse registration order, aggregating all failures.
std::optional<EffectError> unload_host(EffectHost& host);

}  // namespace zeta::runtime

