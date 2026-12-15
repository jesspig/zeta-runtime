#include "zeta/runtime/fiber.hpp"

#include <algorithm>
#include <utility>

namespace zeta::runtime {
namespace {
RuntimeError make_error(RuntimeErrorCode code, const char* message) {
  return RuntimeError{code, message};
}
}  // namespace

bool FiberContext::effect(std::string label, ApplyFn apply, InverseFn inverse) {
  if (runtime_ == nullptr) return false;
  return runtime_->effect_from_context(id_, std::move(label), std::move(apply),
                                       std::move(inverse));
}

bool Runtime::requirements_met(const FiberRecord& record) const {
  for (const auto& req : record.requirements) {
    const auto it = coeffects_.find(req.key);
    if (it == coeffects_.end()) return false;
    if (req.expected.has_value() && !(it->second == *req.expected)) return false;
  }
  return true;
}

bool Runtime::satisfied_now(const FiberRecord& record) const {
  return requirements_met(record);
}

bool Runtime::effect_from_context(FiberId id, std::string label,
                                  FiberContext::ApplyFn apply,
                                  FiberContext::InverseFn inverse) {
  const auto it = fibers_by_id_.find(id);
  if (it == fibers_by_id_.end()) return false;
  FiberRecord& record = it->second;
  if (record.activation_failed) return false;
  bool applied = true;
  if (apply) {
    try { applied = apply(); } catch (...) { applied = false; }
  }
  if (!applied) {
    record.activation_failed = true;
    record.last_error = "apply failed: " + label;
    return false;
  }
  record.stack.push_back(RegisteredEffect{std::move(label), std::move(inverse)});
  return true;
}

bool Runtime::run_rollback(FiberRecord& record) {
  std::vector<RegisteredEffect> retained_reverse;
  for (std::size_t i = record.stack.size(); i > 0; --i) {
    RegisteredEffect& entry = record.stack[i - 1];
    bool ok = true;
    if (entry.inverse) {
      try { ok = entry.inverse(); } catch (...) { ok = false; }
    }
    if (!ok) retained_reverse.push_back(std::move(entry));
  }
  std::reverse(retained_reverse.begin(), retained_reverse.end());
  record.stack = std::move(retained_reverse);
  return record.stack.empty();
}

bool Runtime::run_activation(FiberRecord& record) {
  record.activation_failed = false;
  record.state = FiberState::Active;  // tentative until callback succeeds
  if (record.on_activate) {
    FiberContext ctx(this, record.id, record.name);
    try {
      record.on_activate(ctx);
    } catch (...) {
      record.activation_failed = true;
      record.last_error = "activation callback threw";
    }
  }
  if (record.activation_failed) {
    const bool rolled_back = run_rollback(record);
    record.state = rolled_back ? FiberState::Inactive : FiberState::Frozen;
    if (!rolled_back) record.last_error = "rollback failed during activation";
    return false;
  }
  record.last_error.clear();
  return true;
}

void Runtime::evaluate_one(FiberRecord& record, const std::string& changed_key) {
  if (record.state == FiberState::Frozen) return;
  const bool relevant = changed_key.empty() ||
      std::any_of(record.requirements.begin(), record.requirements.end(),
                  [&](const Requirement& req) { return req.key == changed_key; });
  if (!relevant) return;
  const bool met = requirements_met(record);
  if (met && record.state == FiberState::Inactive) {
    run_activation(record);
  } else if (!met && record.state == FiberState::Active) {
    const bool rolled_back = run_rollback(record);
    record.state = rolled_back ? FiberState::Inactive : FiberState::Frozen;
    if (!rolled_back) record.last_error = "rollback failed";
  }
}

void Runtime::evaluate_all(const std::string& changed_key) {
  if (busy_) {
    pending_keys_.push_back(changed_key);
    return;
  }
  busy_ = true;
  std::deque<std::string> current{changed_key};
  while (!current.empty()) {
    for (const auto& key : current) {
      std::vector<FiberId> ids;
      ids.reserve(fibers_by_id_.size());
      for (const auto& kv : fibers_by_id_) ids.push_back(kv.first);
      for (const FiberId id : ids) {
        const auto it = fibers_by_id_.find(id);
        if (it != fibers_by_id_.end()) evaluate_one(it->second, key);
      }
    }
    current = std::move(pending_keys_);
    pending_keys_.clear();  // moved-from deque is valid but unspecified; normalize
  }
  busy_ = false;
}

AddFiberResult Runtime::add_fiber(FiberSpec spec) {
  AddFiberResult result;
  if (spec.name.empty()) {
    result.error = make_error(RuntimeErrorCode::EmptyFiberName, "fiber name is empty");
    return result;
  }
  for (const auto& req : spec.requirements) {
    if (req.key.empty()) {
      result.error = make_error(RuntimeErrorCode::EmptyRequirementKey,
                                "requirement key is empty");
      return result;
    }
  }
  FiberRecord record;
  record.id = next_id_++;
  record.name = std::move(spec.name);
  record.requirements = std::move(spec.requirements);
  record.on_activate = std::move(spec.on_activate);
  const FiberId id = record.id;
  for (const auto& req : record.requirements) {
    (void)req;
  }
  auto inserted = fibers_by_id_.emplace(id, std::move(record));
  FiberRecord& stored = inserted.first->second;
  result.id = id;
  if (busy_) {
    // Activation callbacks may register fibers; evaluate them after the
    // outermost evaluation completes.
    if (stored.requirements.empty()) pending_keys_.push_back(std::string{});
    for (const auto& req : stored.requirements) pending_keys_.push_back(req.key);
    return result;
  }
  evaluate_all(std::string{});  // empty key means always relevant; busy-guarded
  return result;
}

bool Runtime::remove_fiber(FiberId id) {
  if (busy_) return false;
  const auto it = fibers_by_id_.find(id);
  if (it == fibers_by_id_.end()) return false;
  FiberRecord& record = it->second;
  if (record.state == FiberState::Frozen) return false;
  if (record.state == FiberState::Active) {
    const bool rolled_back = run_rollback(record);
    if (!rolled_back) {
      record.state = FiberState::Frozen;
      record.last_error = "rollback failed";
      return false;
    }
  }
  fibers_by_id_.erase(it);
  return true;
}

ReleaseResult Runtime::release_fiber(FiberId id) {
  ReleaseResult result;
  const auto it = fibers_by_id_.find(id);
  if (it == fibers_by_id_.end()) {
    result.error = make_error(RuntimeErrorCode::UnknownFiber, "unknown fiber");
    return result;
  }
  FiberRecord& record = it->second;
  if (record.state != FiberState::Frozen) {
    result.error = make_error(RuntimeErrorCode::NotFrozen, "fiber is not frozen");
    return result;
  }
  result.discarded = record.stack.size();
  record.stack.clear();
  record.state = FiberState::Inactive;
  record.last_error.clear();
  record.activation_failed = false;
  result.ok = true;
  return result;
}

void Runtime::set_coeffect(std::string key, Value value) {
  coeffects_[key] = std::move(value);
  evaluate_all(key);
}

bool Runtime::erase_coeffect(std::string key) {
  const bool existed = coeffects_.erase(key) > 0;
  if (existed) evaluate_all(key);
  return existed;
}

std::optional<Value> Runtime::coeffect(std::string_view key) const {
  const auto it = coeffects_.find(std::string(key));
  if (it == coeffects_.end()) return std::nullopt;
  return it->second;
}

CoeffectClass Runtime::classify_change(FiberId id, std::string_view changed_key) const {
  const auto it = fibers_by_id_.find(id);
  if (it == fibers_by_id_.end()) return CoeffectClass::Neutral;
  const FiberRecord& record = it->second;
  if (record.state == FiberState::Frozen) return CoeffectClass::Neutral;
  const bool relevant =
      std::any_of(record.requirements.begin(), record.requirements.end(),
                  [&](const Requirement& req) { return req.key == changed_key; });
  if (!relevant) return CoeffectClass::Neutral;
  if (requirements_met(record)) {
    return record.state == FiberState::Inactive ? CoeffectClass::Satisfied
                                                  : CoeffectClass::Neutral;
  }
  return record.state == FiberState::Active ? CoeffectClass::Unsatisfied
                                              : CoeffectClass::Neutral;
}

std::optional<FiberInfo> Runtime::fiber_info(FiberId id) const {
  const auto it = fibers_by_id_.find(id);
  if (it == fibers_by_id_.end()) return std::nullopt;
  const FiberRecord& record = it->second;
  return FiberInfo{record.id, record.name, record.state, record.stack.size(),
                   record.last_error};
}

std::vector<FiberInfo> Runtime::fibers() const {
  std::vector<FiberInfo> out;
  out.reserve(fibers_by_id_.size());
  for (const auto& kv : fibers_by_id_) {
    const FiberRecord& record = kv.second;
    out.push_back(FiberInfo{record.id, record.name, record.state,
                            record.stack.size(), record.last_error});
  }
  return out;
}

std::size_t Runtime::active_count() const {
  std::size_t count = 0;
  for (const auto& kv : fibers_by_id_) {
    if (kv.second.state == FiberState::Active) ++count;
  }
  return count;
}

}  // namespace zeta::runtime

