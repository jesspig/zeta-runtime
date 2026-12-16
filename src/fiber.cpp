#include "zeta/runtime/fiber.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <utility>

#include "zeta/runtime/reflect.hpp"

namespace zeta::runtime {
namespace {
std::atomic<std::uint64_t>& counters_realm() { static std::atomic<std::uint64_t> n{0}; return n; }
std::atomic<std::uint64_t>& counters_symbol() { static std::atomic<std::uint64_t> n{0}; return n; }
std::string join_strings(const std::vector<std::string>& items, const char* sep) {
  std::string out;
  for (std::size_t i = 0; i < items.size(); ++i) { if (i) out += sep; out += items[i]; }
  return out;
}
std::vector<EffectError> to_leaf_errors(const EffectError& error) {
  std::vector<EffectError> out;
  for (const auto& msg : flatten_effect_errors(error)) out.push_back(make_effect_error(msg));
  return out;
}
}  // namespace

Realm make_realm(std::string label) {
  Realm realm;
  realm.id = counters_realm().fetch_add(1) + 1;
  realm.label = std::move(label);
  return realm;
}

CoeffectKey make_key(std::string name) {
  CoeffectKey key;
  key.name = std::move(name);
  key.symbol = counters_symbol().fetch_add(1) + 1;
  return key;
}
CoeffectKey make_key(std::string name,
                     std::map<std::string, std::function<Value(const Value&)>> operations,
                     std::optional<bool> commutative) {
  CoeffectKey key = make_key(std::move(name));
  key.operations = std::move(operations);
  key.commutative = commutative;
  return key;
}

ImplPtr view_get(const View& view, const CoeffectKey& key) {
  for (const auto& entry : view) {
    if (entry.first.symbol == key.symbol) return entry.second;
  }
  return nullptr;
}

bool same_view(const std::optional<View>& left, const std::optional<View>& right) {
  if (!left.has_value() || !right.has_value()) return left.has_value() == right.has_value();
  if (left->size() != right->size()) return false;
  for (const auto& entry : *left) {
    bool found = false;
    for (const auto& other : *right) {
      if (other.first.symbol == entry.first.symbol) {
        if (other.second != entry.second) return false;
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  return true;
}

const char* lifecycle_kind_name(LifecycleState::Kind kind) {
  switch (kind) {
    case LifecycleState::Kind::Pending: return "PENDING";
    case LifecycleState::Kind::Loading: return "LOADING";
    case LifecycleState::Kind::Active: return "ACTIVE";
    case LifecycleState::Kind::Unloading: return "UNLOADING";
    case LifecycleState::Kind::Failed: return "FAILED";
    case LifecycleState::Kind::Disposed: return "DISPOSED";
  }
  return "UNKNOWN";
}

// ---- FiberContext ----

FiberContext::FiberContext(Fiber* fiber, std::shared_ptr<ReflectNode> node)
    : fiber_(fiber), node_(std::move(node)) {}

const std::string& FiberContext::uid() const { return fiber_->uid(); }
EffectHost& FiberContext::host() { return fiber_->host(); }

Disposer FiberContext::effect(std::function<Effect(FiberContext&)> callback,
                              std::optional<std::string> label) {
  return fiber_->host().effect(
      [this, callback](EffectHost&) { return callback(*this); }, std::move(label));
}

Value FiberContext::get(const CoeffectKey& key) {
  auto result = ::zeta::runtime::get(node_, key, true);
  if (result.error_code) throw ReflectAccessException(*result.error_code);
  return *result.value;
}
std::optional<Value> FiberContext::get_optional(const CoeffectKey& key) {
  auto result = ::zeta::runtime::get(node_, key, false);
  return result.value;
}
Disposer FiberContext::set(const CoeffectKey& key, Value value) {
  return reflect_set(node_, key, std::move(value));
}
FiberContext FiberContext::isolate(const CoeffectKey& key, std::optional<Realm> realm) {
  Realm target = realm.has_value() ? *realm : make_realm("isolate:" + key.name);
  return FiberContext(fiber_, ::zeta::runtime::isolate(node_, key, target));
}
FiberContext FiberContext::intercept(const CoeffectKey& key, Value metadata) {
  return FiberContext(fiber_, ::zeta::runtime::intercept(node_, key, std::move(metadata)));
}
FiberContext FiberContext::intercept(const CoeffectKey& key,
                                     std::function<Value(const Value&)> transform) {
  return FiberContext(fiber_,
                      ::zeta::runtime::intercept(node_, key, std::move(transform)));
}
ProvideResult FiberContext::provide(const CoeffectKey& key, Value value, ProvideOptions options) {
  return fiber_->provide(key, std::move(value), std::move(options));
}

// ---- Fiber ----

Fiber::Fiber(FiberSystem* system, FiberSpec spec)
    : system_(system), spec_(std::move(spec)) {
  realm_ = spec_.realm.has_value() ? *spec_.realm : system_->default_realm();
  parent_ = spec_.parent;
  host_ = create_effect_host(spec_.uid, system_->observer());
  node_ = create_node(spec_.uid, nullptr, spec_.inject);
  bind_realm(node_, realm_);
  bind_fiber(node_, this);
  bind_resolver(node_, [this](const CoeffectKey& key, Realm realm) {
    return std::optional<ImplPtr>(system_->committed_for(key, realm));
  });
  if (parent_) {
    try { parent_ref_ = parent_->shared_from_this(); } catch (...) {}
    parent_->children_.insert(this);
    parent_->host_->add_raw_disposer([this]() { return remove(); });
  }
}

Fiber::~Fiber() {
  if (parent_ref_) parent_ref_->children_.erase(this);
  else if (parent_) parent_->children_.erase(this);
  for (auto& dep : dependencies_) {
    if (dep.second && dep.second->provider) dep.second->provider->dependents_.erase(this);
  }
  for (auto& provided : provided_) provided.second->released = true;
}

void Fiber::set_state(LifecycleState next) {
  std::lock_guard lock(state_mu_);
  state_ = std::move(next);
}

void Fiber::init() {
  if (!spec_.auto_provide) return;
  for (const auto& key : spec_.provide) {
    Value value = Value::string(key.name);
    const auto vit = spec_.values.find(key.symbol);
    if (vit != spec_.values.end()) value = vit->second;
    ProvideOptions options;
    const auto cit = spec_.checks.find(key.symbol);
    if (cit != spec_.checks.end()) options.check = cit->second;
    auto result = provide(key, std::move(value), std::move(options));
    if (result.error) throw FiberFailure{*result.error};
  }
}

FiberContext Fiber::context() { return FiberContext(this, node_); }

ProvideResult Fiber::provide(const CoeffectKey& key, Value value, ProvideOptions options) {
  ProvideResult result;
  const std::lock_guard<std::recursive_mutex> lock(system_->mutex_);
  const auto previous = provided_.find(key.symbol);
  if (previous != provided_.end()) release_binding(previous->second);
  auto claimed = system_->claim(key, realm_, std::move(value), this,
                                std::move(options.check), std::move(options.consult));
  if (claimed.error) { result.error = claimed.error; return result; }
  provided_[key.symbol] = claimed.binding;
  auto armed = std::make_shared<std::atomic<bool>>(true);
  result.disposer = [this, armed, binding = claimed.binding, symbol = key.symbol]()
      -> std::optional<EffectError> {
    if (!armed->exchange(false)) return std::nullopt;
    const auto it = provided_.find(symbol);
    if (it != provided_.end() && it->second == binding) provided_.erase(it);
    release_binding(binding);
    finalize_retired_bindings();
    return std::nullopt;
  };
  return result;
}

std::optional<EffectError> Fiber::refresh() {
  auto lock = system_->lock_system_try();
  if (!lock.owns_lock()) {
    system_->track([this] { return refresh(); });
    return std::nullopt;
  }
  if ((remove_requested_ && !pending_load_) || is_disposed() || is_failed()) return std::nullopt;
  if (transition_active_) { refresh_queued_ = true; return std::nullopt; }
  transition_active_ = true;
  auto result = refresh_loop();
  transition_active_ = false;
  system_->pump_queue();
  return result;
}

bool Fiber::load_ready() const {
  return pending_load_ &&
         pending_load_->source.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
}

std::optional<EffectError> Fiber::refresh_loop() {
  std::optional<EffectError> result;
  while (true) {
    refresh_queued_ = false;
    if (pending_load_) {
      if (!load_ready()) break;
      auto pending = std::move(pending_load_);
      auto err = reload(pending->target, pending->generation, pending.get());
      if (err && !result) result = err;
      if (remove_requested_ || is_disposed()) break;
    }
    if (!updating_ && !pending_updates_.empty()) {
      auto config = std::move(pending_updates_.front());
      pending_updates_.pop_front();
      auto err = update_body(std::move(config));
      if (!result) result = err;
      if (!pending_load_ && !pending_updates_.empty()) continue;
      break;
    }
    if (remove_requested_ || is_disposed() || is_failed()) break;
    auto target = system_->view_for(spec_.inject, realm_, spec_.uid);
    if (same_view(target, target_)) break;
    target_ = target;
    const std::uint64_t generation = ++target_generation_;
    const LifecycleState previous = state_;
    View committed = previous.has_committed() ? previous.committed
        : (target.has_value() ? *target : View{});
    Disposer previous_dispose = previous.dispose ? previous.dispose : noop_disposer();
    std::optional<EffectError> err;
    if (!target || previous.kind == LifecycleState::Kind::Active) {
      set_state({LifecycleState::Kind::Unloading, {}, committed, previous_dispose});
      err = unload();
    } else {
      set_state({LifecycleState::Kind::Loading, {}, committed, noop_disposer()});
      err = reload(*target, generation);
    }
    if (err && !result) result = err;
    if (refresh_queued_) continue;
    break;
  }
  return result;
}

std::optional<EffectError> Fiber::update(std::optional<Value> config) {
  auto lock = system_->lock_system_try();
  if (!lock.owns_lock()) {
    system_->track([this, config] { return update(config); });
    return std::nullopt;
  }
  if (remove_requested_ || is_disposed()) return std::nullopt;
  if (pending_load_ || (transition_active_ && spec_.async_apply)) {
    pending_updates_.push_back(std::move(config));
    refresh_queued_ = true;
    return std::nullopt;
  }
  if (transition_active_) {
    system_->track([this, config] { return update_body(config); });
    return std::nullopt;
  }
  transition_active_ = true;
  auto result = update_body(config);
  transition_active_ = false;
  system_->pump_queue();
  return result;
}

std::optional<EffectError> Fiber::update_body(std::optional<Value> config) {
  if (config.has_value()) spec_.config = config;
  ++revision_;
  updating_ = true;
  std::optional<EffectError> result;
  if (state_.kind == LifecycleState::Kind::Failed) {
    set_state({});
  }
  if (state_.has_committed()) {
    target_.reset();
    ++target_generation_;
    set_state({LifecycleState::Kind::Unloading, {}, state_.committed, state_.dispose});
    result = unload();
  }
  target_.reset();
  ++target_generation_;
  auto refresh_err = refresh_loop();
  if (!result) result = refresh_err;
  updating_ = false;
  return result;
}

std::optional<EffectError> Fiber::remove() {
  auto lock = system_->lock_system_try();
  if (!lock.owns_lock()) {
    system_->track([this] { return remove(); });
    return std::nullopt;
  }
  if (is_disposed()) return remove_result_;
  if (removing_) return remove_result_;
  if (pending_load_) {
    target_.reset();
    remove_requested_ = true;
    pending_updates_.clear();
    return std::nullopt;
  }
  if (transition_active_) {
    system_->track([this] { return remove_body(); });
    return std::nullopt;
  }
  transition_active_ = true;
  removing_ = true;
  auto result = remove_body();
  removing_ = false;
  transition_active_ = false;
  system_->pump_queue();
  return result;
}

std::optional<EffectError> Fiber::remove_body() {
  remove_requested_ = true;
  target_.reset();
  ++target_generation_;
  std::vector<Fiber*> child_snapshot(children_.begin(), children_.end());
  std::vector<EffectError> child_errors;
  for (Fiber* child : child_snapshot) {
    if (auto err = child->remove()) child_errors.push_back(*err);
  }
  std::optional<EffectError> own_error;
  if (!is_disposed() && state_.kind != LifecycleState::Kind::Pending &&
      state_.kind != LifecycleState::Kind::Failed) {
    const LifecycleState previous = state_;
    set_state({LifecycleState::Kind::Unloading, {}, previous.committed,
               previous.dispose ? previous.dispose : noop_disposer()});
    own_error = unload();
  } else if (!is_disposed()) {
    release_provided();
    clear_dependencies();
    finalize_disposed();
  }
  std::optional<EffectError> final_error;
  if (own_error) {
    final_error = own_error;
  } else if (!child_errors.empty()) {
    final_error = aggregate_effect_error(std::move(child_errors),
                                         "child fiber teardown 失败");
  }
  remove_result_ = final_error;
  return final_error;
}

std::optional<EffectError> Fiber::fail_load(EffectError error) {
  release_provided();
  std::vector<EffectError> cleanup_leaves;
  if (auto cleanup = unload_host(*host_)) {
    cleanup_leaves = to_leaf_errors(*cleanup);
  }
  clear_dependencies();
  for (auto& binding : retired_bindings_) binding->available = false;
  retired_bindings_.clear();
  loaded_ = false;
  LifecycleState failed;
  failed.kind = LifecycleState::Kind::Failed;
  if (cleanup_leaves.empty()) {
    failed.error = error.message;
    // Keep structured children on the state error via message flattening:
    // state stores the leaf messages joined deterministically.
    auto leaves = flatten_effect_errors(error);
    failed.error = join_strings(leaves, "; ");
  } else {
    std::vector<EffectError> all{error};
    all.insert(all.end(), cleanup_leaves.begin(), cleanup_leaves.end());
    failed.error = join_strings(flatten_effect_errors(
        aggregate_effect_error(std::move(all), "fiber load 失败")), "; ");
  }
  set_state(std::move(failed));
  if (remove_requested_) {
    auto failure = make_effect_error(state_.error);
    if (auto cleanup = remove_body()) {
      return aggregate_effect_error({failure, *cleanup}, "fiber load 失败");
    }
    return failure;
  }
  return std::nullopt;
}

std::optional<EffectError> Fiber::reload(const View& target, std::uint64_t generation,
                                        PendingLoad* completed) {
  try {
    if (!completed && loaded_) release_provided();
    FiberContext ctx(this, node_);
    if (!completed && spec_.async_apply) {
      auto load = std::make_unique<PendingLoad>(PendingLoad{ctx, target, generation, {}});
      load->source = spec_.async_apply(load->context, spec_.config);
      if (load->source.wait_for(std::chrono::milliseconds(0)) == std::future_status::deferred) {
        load->source = std::async(std::launch::async, [source = std::move(load->source)]() mutable {
          return source.get();
        });
      }
      pending_load_ = std::move(load);
      return std::nullopt;
    }
    Effect source = completed ? completed->source.get()
                              : spec_.apply ? spec_.apply(ctx, spec_.config) : Effect::noop();
    const auto guard = [this, generation, completed] {
      return generation == target_generation_ && (completed || !remove_requested_);
    };
    auto executed = execute_effect(source, guard);
    if (executed.error) throw FiberFailure{*executed.error};
    Disposer dispose = executed.inverse.has_value() ? *executed.inverse : noop_disposer();
    if (completed && remove_requested_) {
      set_state({LifecycleState::Kind::Unloading, {}, state_.committed, dispose});
      return remove_body();
    }
    if (generation == target_generation_ && !remove_requested_) {
      commit_dependencies(target);
      loaded_ = true;
      set_state({LifecycleState::Kind::Active, {}, target, dispose});
      for (auto& dep : dependencies_) {
        if (dep.second && dep.second->provider) {
          dep.second->provider->finalize_retired_bindings();
        }
      }
      system_->notify(spec_.provide, realm_);
    } else {
      const LifecycleState previous = state_;
      set_state({LifecycleState::Kind::Unloading, {},
                 previous.has_committed() ? previous.committed : target, dispose});
      if (auto err = unload()) throw FiberFailure{*err};
    }
    return std::nullopt;
  } catch (const FiberFailure& failure) {
    return fail_load(failure.error);
  } catch (const std::exception& e) {
    return fail_load(make_effect_error(e.what()));
  } catch (...) {
    return fail_load(make_effect_error("unknown error"));
  }
}

std::optional<EffectError> Fiber::unload() {
  const View previous_committed = state_.has_committed() ? state_.committed : View{};
  release_provided();
  const auto deadline = std::chrono::steady_clock::now() +
      std::chrono::milliseconds(static_cast<long long>(system_->guard_timeout_ms()));
  while (true) {
    std::vector<std::string> active_uids;
    std::set<const Impl*> retired_impls;
    for (const auto& binding : retired_bindings_) retired_impls.insert(binding->impl.get());
    for (Fiber* dependent : dependents_) {
      const LifecycleState ds = dependent->state();
      if (!ds.has_committed()) continue;
      for (const auto& entry : ds.committed) {
        if (retired_impls.count(entry.second.get())) { active_uids.push_back(dependent->uid()); break; }
      }
    }
    if (active_uids.empty()) break;
    if (std::chrono::steady_clock::now() >= deadline) {
      system_->record_guard_timeout(
          GuardTimeoutDiagnostic{spec_.uid, system_->guard_timeout_ms(), active_uids},
          make_effect_error("FIBER_GUARD_TIMEOUT: " + spec_.uid + " 等待 " +
                            join_strings(active_uids, ",") + " 去活超过 " +
                            std::to_string(system_->guard_timeout_ms()) + "ms"));
      break;
    }
    system_->pump_queue();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  std::vector<EffectError> errors;
  if (state_.kind == LifecycleState::Kind::Unloading) {
    std::optional<EffectError> dispose_err;
    Disposer dispose_fn = state_.dispose ? state_.dispose : noop_disposer();
    std::thread worker([&dispose_fn, &dispose_err] {
      try { dispose_err = dispose_fn(); } catch (const std::exception& e) {
        dispose_err = make_effect_error(e.what());
      } catch (...) { dispose_err = make_effect_error("unknown error"); }
    });
    auto host_err = unload_host(*host_);
    worker.join();
    if (dispose_err) {
      auto leaves = to_leaf_errors(*dispose_err);
      errors.insert(errors.end(), leaves.begin(), leaves.end());
    }
    if (host_err) {
      auto leaves = to_leaf_errors(*host_err);
      errors.insert(errors.end(), leaves.begin(), leaves.end());
    }
  }
  clear_dependencies();
  if (!updating_) {
    for (auto& binding : retired_bindings_) binding->available = false;
    retired_bindings_.clear();
  }
  loaded_ = false;
  finalize_retired_bindings();
  if (remove_requested_) {
    finalize_disposed();
  } else {
    set_state({});
    if (target_.has_value()) {
      const View next = *target_;
      const std::uint64_t generation = target_generation_;
      set_state({LifecycleState::Kind::Loading, {}, previous_committed, noop_disposer()});
      (void)reload(next, generation);
    }
  }
  if (!errors.empty()) {
    return aggregate_effect_error(std::move(errors), "fiber unload teardown 失败");
  }
  return std::nullopt;
}

void Fiber::commit_dependencies(const View& target) {
  clear_dependencies();
  for (const auto& entry : target) {
    auto binding = system_->binding_for_impl(entry.first, realm_, entry.second);
    if (!binding || !binding->provider) continue;
    dependencies_[entry.first.symbol] = binding;
    binding->provider->dependents_.insert(this);
    binding->provider->committed_dependents_->insert(spec_.uid);
  }
}

void Fiber::clear_dependencies() {
  for (auto& dep : dependencies_) {
    const BindingPtr& binding = dep.second;
    if (binding && binding->provider) {
      binding->provider->dependents_.erase(this);
      binding->provider->committed_dependents_->erase(spec_.uid);
      binding->provider->finalize_retired_bindings();
    }
  }
  dependencies_.clear();
}

void Fiber::release_provided() {
  std::vector<BindingPtr> snapshot;
  for (auto& kv : provided_) snapshot.push_back(kv.second);
  provided_.clear();
  for (auto& binding : snapshot) release_binding(binding);
}

void Fiber::release_binding(const BindingPtr& binding) {
  if (!binding || binding->released) return;
  system_->release(binding);
  retired_bindings_.insert(binding);
}

void Fiber::finalize_retired_bindings() {
  std::vector<BindingPtr> snapshot(retired_bindings_.begin(), retired_bindings_.end());
  for (auto& binding : snapshot) {
    if (!dependents_.empty()) continue;
    bool still_committed = false;
    for (const auto& kv : system_->fibers_) {
      const LifecycleState fs = kv.second->state();
      if (!fs.has_committed()) continue;
      for (const auto& entry : fs.committed) {
        if (entry.second == binding->impl) still_committed = true;
      }
    }
    if (still_committed) continue;
    binding->available = false;
    retired_bindings_.erase(binding);
  }
}

void Fiber::finalize_disposed() {
  release_provided();
  clear_dependencies();
  for (auto& binding : retired_bindings_) binding->available = false;
  retired_bindings_.clear();
  loaded_ = false;
  system_->unsubscribe(this);
  if (parent_) parent_->children_.erase(this);
  const auto it = system_->fibers_.find(spec_.uid);
  if (it != system_->fibers_.end() && it->second.get() == this) system_->fibers_.erase(it);
  set_state({LifecycleState::Kind::Disposed, {}, {}, {}});
}

// ---- FiberSystem ----

FiberSystem::FiberSystem(FiberSystemOptions options)
    : observer_(options.observer), default_realm_(make_realm("cordis:default-realm")) {
  if (options.guard_timeout_ms.has_value()) guard_timeout_ms_ = *options.guard_timeout_ms;
}

std::size_t FiberSystem::fibers_size() const {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  return fibers_.size();
}
std::shared_ptr<Fiber> FiberSystem::fiber(const std::string& uid) const {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  const auto it = fibers_.find(uid);
  return it == fibers_.end() ? nullptr : it->second;
}
std::vector<GuardTimeoutDiagnostic> FiberSystem::diagnostics() const {
  const std::lock_guard<std::mutex> lock(queue_mu_);
  return diagnostics_;
}

std::unique_lock<std::recursive_mutex> FiberSystem::lock_system_try() {
  return std::unique_lock<std::recursive_mutex>(mutex_, std::try_to_lock);
}

CreateResult FiberSystem::create(FiberSpec spec) {
  CreateResult result;
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  std::shared_ptr<Fiber> fiber;
  try {
    fiber = std::make_shared<Fiber>(this, std::move(spec));
    fiber->init();
  } catch (const Fiber::FiberFailure& failure) {
    result.error = failure.error;
    return result;
  } catch (const std::exception& e) {
    result.error = make_effect_error(e.what());
    return result;
  }
  fibers_[fiber->uid()] = fiber;
  subscribe(fiber.get());
  result.fiber = fiber;
  return result;
}

ClaimResult FiberSystem::claim(const CoeffectKey& key, Realm realm, Value value, Fiber* provider,
                               std::function<bool()> check,
                               std::function<bool(const Value&)> consult) {
  ClaimResult result;
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  auto& realm_bindings = bindings_[realm.id];
  const auto previous = realm_bindings.find(key.symbol);
  if (previous != realm_bindings.end() && !previous->second->released) {
    result.error = make_effect_error(std::string(kProviderDuplicate) + ": " + key.name + "@" +
                                     realm.to_string());
    return result;
  }
  auto binding = std::make_shared<ProviderBinding>();
  binding->key = key;
  binding->realm = realm;
  binding->provider = provider;
  try { binding->provider_ref = provider->shared_from_this(); } catch (...) {}
  std::uint64_t& generation_slot = revisions_[realm.id][key.symbol];
  const std::uint64_t generation = ++generation_slot;
  auto impl = std::make_shared<Impl>();
  impl->uid = provider->uid();
  impl->value = value;
  impl->dependents = provider->committed_dependents_;
  impl->isolate = realm;
  impl->generation = generation;
  std::weak_ptr<ProviderBinding> weak_binding = binding;
  impl->check = [weak_binding, check]() {
    auto locked = weak_binding.lock();
    if (!locked || !locked->available) return false;
    return check ? check() : true;
  };
  if (consult) impl->consult = consult;
  auto root_impl = std::make_shared<Impl>(*impl);
  root_impl->check = [weak_binding, check]() {
    auto locked = weak_binding.lock();
    if (!locked || locked->released) return false;
    const auto kind = locked->provider ? locked->provider->kind() : LifecycleState::Kind::Disposed;
    if (kind != LifecycleState::Kind::Active && kind != LifecycleState::Kind::Loading) return false;
    return check ? check() : true;
  };
  binding->impl = impl;
  binding->root_impl = root_impl;
  realm_bindings[key.symbol] = binding;
  {
    std::lock_guard publish(published_mu_);
    latest_bindings_[realm.id][key.symbol] = binding;
  }
  result.binding = binding;
  if (provider->kind() != LifecycleState::Kind::Loading) {
    notify(std::vector<CoeffectKey>{key}, realm);
  }
  return result;
}

void FiberSystem::release(const BindingPtr& binding) {
  if (!binding) return;
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  if (binding->released) return;
  binding->released = true;
  auto realm_it = bindings_.find(binding->realm.id);
  if (realm_it != bindings_.end()) {
    const auto it = realm_it->second.find(binding->key.symbol);
    if (it != realm_it->second.end() && it->second == binding) realm_it->second.erase(it);
  }
  Fiber* provider = binding->provider;
  if (provider && provider->kind() != LifecycleState::Kind::Loading && !provider->updating()) {
    notify(std::vector<CoeffectKey>{binding->key}, binding->realm);
  }
}

ImplPtr FiberSystem::committed_for(const CoeffectKey& key, Realm realm) const {
  std::lock_guard lock(published_mu_);
  const auto realm_it = latest_bindings_.find(realm.id);
  if (realm_it == latest_bindings_.end()) return nullptr;
  const auto it = realm_it->second.find(key.symbol);
  return it == realm_it->second.end() ? nullptr : it->second->root_impl;
}
std::uint64_t FiberSystem::revision_of(const CoeffectKey& key, Realm realm) const {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  const auto realm_it = revisions_.find(realm.id);
  if (realm_it == revisions_.end()) return 0;
  const auto it = realm_it->second.find(key.symbol);
  return it == realm_it->second.end() ? 0 : it->second;
}
void FiberSystem::forget(const CoeffectKey& key, Realm realm) {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  std::lock_guard publish(published_mu_);
  const auto realm_it = latest_bindings_.find(realm.id);
  if (realm_it != latest_bindings_.end()) realm_it->second.erase(key.symbol);
}
void FiberSystem::dispose_realm(Realm realm) {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  bindings_.erase(realm.id);
  {
    std::lock_guard publish(published_mu_);
    latest_bindings_.erase(realm.id);
  }
  revisions_.erase(realm.id);
  subscribers_.erase(realm.id);
}

BindingPtr FiberSystem::active_binding(const CoeffectKey& key, Realm realm) const {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  const auto realm_it = bindings_.find(realm.id);
  if (realm_it == bindings_.end()) return nullptr;
  const auto it = realm_it->second.find(key.symbol);
  if (it == realm_it->second.end()) return nullptr;
  const BindingPtr& binding = it->second;
  if (!binding || binding->released || !binding->provider ||
      binding->provider->kind() != LifecycleState::Kind::Active) return nullptr;
  if (binding->impl && binding->impl->check && !binding->impl->check()) return nullptr;
  return binding;
}
BindingPtr FiberSystem::binding_for_impl(const CoeffectKey& key, Realm realm,
                                         const ImplPtr& impl) const {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  const auto realm_it = bindings_.find(realm.id);
  if (realm_it != bindings_.end()) {
    const auto it = realm_it->second.find(key.symbol);
    if (it != realm_it->second.end() && it->second->impl == impl) return it->second;
  }
  const auto latest_it = latest_bindings_.find(realm.id);
  if (latest_it != latest_bindings_.end()) {
    const auto it = latest_it->second.find(key.symbol);
    if (it != latest_it->second.end() && it->second->impl == impl) return it->second;
  }
  return nullptr;
}

std::optional<View> FiberSystem::view_for(const std::vector<CoeffectKey>& names, Realm realm,
                                          const std::string& except_uid) const {
  View view;
  for (const auto& name : names) {
    auto binding = active_binding(name, realm);
    if (!binding || !binding->provider || binding->provider->uid() == except_uid) return std::nullopt;
    view.push_back({name, binding->impl});
  }
  return view;
}
Fiber* FiberSystem::provider_of(const CoeffectKey& key, const std::string& except_uid,
                                Realm realm) const {
  auto binding = active_binding(key, realm);
  if (!binding || !binding->provider) return nullptr;
  return binding->provider->uid() == except_uid ? nullptr : binding->provider;
}

void FiberSystem::subscribe(Fiber* fiber) {
  auto& by_key = subscribers_[fiber->realm().id];
  for (const auto& key : fiber->spec().inject) by_key[key.symbol].insert(fiber);
}
void FiberSystem::unsubscribe(Fiber* fiber) {
  auto realm_it = subscribers_.find(fiber->realm().id);
  if (realm_it == subscribers_.end()) return;
  bool all_empty = true;
  for (auto& kv : realm_it->second) {
    kv.second.erase(fiber);
    if (!kv.second.empty()) all_empty = false;
  }
  if (all_empty) subscribers_.erase(realm_it);
}

void FiberSystem::notify(std::optional<std::vector<CoeffectKey>> keys,
                         std::optional<Realm> realm) {
  const std::lock_guard<std::recursive_mutex> lock(mutex_);
  std::set<std::uint64_t> wanted;
  const bool has_filter = keys.has_value();
  if (has_filter) for (const auto& k : *keys) wanted.insert(k.symbol);
  std::vector<Fiber*> targets;
  std::set<Fiber*> seen;
  for (const auto& realm_entry : subscribers_) {
    if (realm.has_value() && realm_entry.first != realm->id) continue;
    for (const auto& by_key : realm_entry.second) {
      if (has_filter && !wanted.count(by_key.first)) continue;
      for (Fiber* fiber : by_key.second) {
        if (seen.insert(fiber).second) targets.push_back(fiber);
      }
    }
  }
  for (Fiber* fiber : targets) {
    track([fiber] { return fiber->refresh(); });
  }
}

void FiberSystem::track(std::function<std::optional<EffectError>()> op) {
  {
    const std::lock_guard<std::mutex> lock(queue_mu_);
    pending_.push_back(std::move(op));
  }
  auto lock = lock_system_try();
  if (lock.owns_lock()) pump_queue();
}

void FiberSystem::pump_queue() {
  // Reentrant by design: a transition running inside the pump may need
  // dependent refreshes drained to make unload guard progress.
  const bool outermost = !pumping_;
  pumping_ = true;
  while (true) {
    std::function<std::optional<EffectError>()> op;
    {
      const std::lock_guard<std::mutex> lock(queue_mu_);
      if (pending_.empty()) break;
      op = std::move(pending_.front());
      pending_.pop_front();
    }
    std::optional<EffectError> err;
    try { err = op(); } catch (const std::exception& e) { err = make_effect_error(e.what()); }
    catch (...) { err = make_effect_error("unknown error"); }
    if (err) {
      const std::lock_guard<std::mutex> lock(queue_mu_);
      failures_.push_back(std::move(*err));
    }
  }
  if (outermost) pumping_ = false;
}

DrainResult FiberSystem::drain(std::uint64_t timeout_ms) {
  DrainResult result;
  std::unique_lock lock(mutex_);
  if (pumping_) return result;
  const auto deadline = std::chrono::steady_clock::now() +
      std::chrono::milliseconds(static_cast<long long>(timeout_ms));
  pumping_ = true;
  while (true) {
    std::function<std::optional<EffectError>()> op;
    bool empty = false;
    {
      const std::lock_guard<std::mutex> lock_queue(queue_mu_);
      empty = pending_.empty();
      if (!empty) { op = std::move(pending_.front()); pending_.pop_front(); }
    }
    if (empty) {
      bool waiting = false;
      for (const auto& [uid, fiber] : fibers_) {
        if (!fiber->pending_load_) continue;
        waiting = true;
        if (fiber->load_ready()) {
          op = [fiber] { return fiber->refresh(); };
          break;
        }
      }
      if (!waiting) break;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      if (!empty) {
        std::lock_guard queue_lock(queue_mu_);
        pending_.push_front(std::move(op));
      }
      pumping_ = false;
      std::vector<std::string> unsettled;
      std::vector<std::string> all;
      for (const auto& kv : fibers_) {
        all.push_back(kv.first);
        const auto kind = kv.second->kind();
        if (kind == LifecycleState::Kind::Loading || kind == LifecycleState::Kind::Unloading) {
          unsettled.push_back(kv.first + ":" + lifecycle_kind_name(kind));
        }
      }
      const std::string suffix = unsettled.empty() ? join_strings(all, ",") : join_strings(unsettled, ",");
      result.error = make_effect_error("FIBER_DRAIN_TIMEOUT: " +
                                       (suffix.empty() ? std::string("unknown pending transition") : suffix));
      return result;
    }
    if (!op) {
      pumping_ = false;
      lock.unlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      lock.lock();
      pumping_ = true;
      continue;
    }
    std::optional<EffectError> err;
    try { err = op(); } catch (const std::exception& e) { err = make_effect_error(e.what()); }
    catch (...) { err = make_effect_error("unknown error"); }
    if (err) {
      const std::lock_guard<std::mutex> lock_queue(queue_mu_);
      failures_.push_back(std::move(*err));
    }
  }
  pumping_ = false;
  std::vector<EffectError> failures;
  {
    const std::lock_guard<std::mutex> lock_queue(queue_mu_);
    failures.swap(failures_);
  }
  if (!failures.empty()) {
    result.error = aggregate_effect_error(std::move(failures), "fiber transition teardown 失败");
  }
  return result;
}

void FiberSystem::record_guard_timeout(GuardTimeoutDiagnostic diagnostic, EffectError error) {
  const std::lock_guard<std::mutex> lock(queue_mu_);
  diagnostics_.push_back(std::move(diagnostic));
  failures_.push_back(std::move(error));
}

}  // namespace zeta::runtime

