#pragma once

// Fiber kernel and coeffect-driven lifecycle (IF-02). Original design:
// a fiber is activated only when its coeffect requirements are satisfied
// (there is deliberately no public activate bypass, DR-01). During
// activation the callback registers effects through FiberContext; the
// runtime accumulates the inverse of each applied effect and, on
// deactivation, runs them in reverse order. A failed rollback freezes
// the fiber (DR-02): it rejects reactivation until release_fiber performs
// the manual disposal of the retained inverses.
//
// Reentrancy is defined: a coeffect change made from inside an
// activation (or rollback) callback applies its value immediately, but
// lifecycle evaluation is deferred to a FIFO queue drained after the
// outermost evaluation, in the order the changes were made. During the
// deferral, classify_change already reflects the new values while fiber
// states still show the not-yet-transitioned state.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "zeta/runtime/value.hpp"

namespace zeta::runtime {

using FiberId = std::uint64_t;

enum class FiberState { Inactive, Active, Frozen };

// Action class of a coeffect change for one fiber: Satisfied means the
// change makes the fiber eligible and it is not active yet, Unsatisfied
// means the change breaks satisfaction for an active fiber, and Neutral
// means the change requires no transition (unrelated key, still
// satisfied while active, or still unsatisfied while inactive).
enum class CoeffectClass { Satisfied, Unsatisfied, Neutral };

enum class RuntimeErrorCode {
  None = 0,
  EmptyFiberName,
  EmptyRequirementKey,
  UnknownFiber,
  NotFrozen,
  FrozenFiber,
};

struct RuntimeError {
  RuntimeErrorCode code = RuntimeErrorCode::None;
  std::string message;
};

struct Requirement {
  std::string key;
  std::optional<Value> expected;  // nullopt means presence-only

  static Requirement equals(std::string key, Value expected_value) {
    return Requirement{std::move(key), std::move(expected_value)};
  }
  static Requirement present(std::string key) {
    return Requirement{std::move(key), std::nullopt};
  }
};

class Runtime;

class FiberContext {
 public:
  using ApplyFn = std::function<bool()>;
  using InverseFn = std::function<bool()>;

  // Runs apply now. On success the inverse is accumulated on the owning
  // fiber stack and true is returned. On failure nothing is accumulated
  // the activation is marked failed, and later effect calls in the same
  // activation do not apply anything.
  bool effect(std::string label, ApplyFn apply, InverseFn inverse);

  FiberId fiber_id() const { return id_; }
  const std::string& fiber_name() const { return name_; }

 private:
  friend class Runtime;
  FiberContext(Runtime* runtime, FiberId id, std::string name)
      : runtime_(runtime), id_(id), name_(std::move(name)) {}
  Runtime* runtime_;
  FiberId id_;
  std::string name_;
};

struct FiberSpec {
  std::string name;
  std::vector<Requirement> requirements;
  std::function<void(FiberContext&)> on_activate;
};

struct FiberInfo {
  FiberId id = 0;
  std::string name;
  FiberState state = FiberState::Inactive;
  std::size_t registered_effects = 0;
  std::string last_error;
};

struct AddFiberResult {
  std::optional<FiberId> id;
  std::optional<RuntimeError> error;
  bool ok() const { return id.has_value() && !error.has_value(); }
};

struct ReleaseResult {
  bool ok = false;
  std::size_t discarded = 0;
  std::optional<RuntimeError> error;
};

class Runtime {
 public:
  Runtime() = default;
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  // Registers a fiber and evaluates it against the current coeffect
  // values, so a fiber whose requirements already hold activates here.
  // This evaluation is the only activation path.
  AddFiberResult add_fiber(FiberSpec spec);

  // Erases a fiber. An active fiber is rolled back first; when rollback
  // fails the fiber freezes and remove returns false until release_fiber
  // completes the manual disposal. Frozen fibers refuse removal.
  bool remove_fiber(FiberId id);

  // Manual disposal (DR-02): discards the inverses retained by a frozen
  // fiber without executing them, returning the fiber to Inactive.
  ReleaseResult release_fiber(FiberId id);

  void set_coeffect(std::string key, Value value);
  bool erase_coeffect(std::string key);
  std::optional<Value> coeffect(std::string_view key) const;

  CoeffectClass classify_change(FiberId id, std::string_view changed_key) const;

  std::optional<FiberInfo> fiber_info(FiberId id) const;
  std::vector<FiberInfo> fibers() const;
  std::size_t active_count() const;
  std::size_t size() const { return fibers_by_id_.size(); }

 private:
  friend class FiberContext;
  struct RegisteredEffect {
    std::string label;
    FiberContext::InverseFn inverse;
  };
  struct FiberRecord {
    FiberId id = 0;
    std::string name;
    std::vector<Requirement> requirements;
    std::function<void(FiberContext&)> on_activate;
    FiberState state = FiberState::Inactive;
    std::vector<RegisteredEffect> stack;
    std::string last_error;
    bool activation_failed = false;
  };

  bool requirements_met(const FiberRecord& record) const;
  bool satisfied_now(const FiberRecord& record) const;
  void evaluate_all(const std::string& changed_key);
  void evaluate_one(FiberRecord& record, const std::string& changed_key);
  bool run_activation(FiberRecord& record);
  // Runs inverses in reverse order, retaining only failures. Returns
  // true when every inverse succeeded.
  bool run_rollback(FiberRecord& record);
  bool effect_from_context(FiberId id, std::string label,
                           FiberContext::ApplyFn apply,
                           FiberContext::InverseFn inverse);

  std::map<FiberId, FiberRecord> fibers_by_id_;
  std::unordered_map<std::string, Value> coeffects_;
  FiberId next_id_ = 1;
  bool busy_ = false;
  std::deque<std::string> pending_keys_;  // FIFO in call order
};

inline const char* fiber_state_name(FiberState state) {
  switch (state) {
    case FiberState::Inactive: return "inactive";
    case FiberState::Active: return "active";
    case FiberState::Frozen: return "frozen";
  }
  return "unknown";
}

}  // namespace zeta::runtime

