#pragma once

// Fiber kernel: six-state lifecycle, provider bindings per realm,
// coeffect-driven activation (translation of the TS cordis fiber
// module, audit R1/R4-R6/R9-R16). Observable semantics:
// - A fiber is created PENDING and activates only through refresh()
//   when viewFor() finds an ACTIVE, check-passing provider for every
//   injected key (excluding self-provided keys).
// - FAILED never retries on its own; only update() returns it to
//   PENDING and reloads. DISPOSED is terminal.
// - update() bumps revision, unloads with notifications suppressed,
//   then refreshes. Unload waits (bounded by guardTimeoutMs) for
//   committed dependents to deactivate, recording a diagnostic on
//   timeout, then force-continues.
// - claim() of an unreleased (realm,key) throws PROVIDER_DUPLICATE;
//   committedFor() exposes the root impl with its generation.
// The invented Frozen/release_fiber semantics of the previous draft
// are removed; rollback failure now follows the TS FAILED path.

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "zeta/runtime/effect.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::runtime {

using FiberId = std::string;

struct Realm {
  std::uint64_t id = 0;
  std::string label;
  bool operator==(const Realm& o) const { return id == o.id; }
  bool operator!=(const Realm& o) const { return id != o.id; }
  bool operator<(const Realm& o) const { return id < o.id; }
  std::string to_string() const { return "Symbol(" + label + ")"; }
};
Realm make_realm(std::string label);

struct CoeffectKey {
  std::string name_space = "@zeta-agent/cordis";
  std::string name;
  std::uint64_t symbol = 0;
  std::optional<std::map<std::string, std::function<Value(const Value&)>>> operations;
  std::optional<bool> commutative;
  bool operator==(const CoeffectKey& o) const { return symbol == o.symbol; }
  bool operator!=(const CoeffectKey& o) const { return symbol != o.symbol; }
  bool operator<(const CoeffectKey& o) const { return symbol < o.symbol; }
};
CoeffectKey make_key(std::string name);
CoeffectKey make_key(std::string name,
                     std::map<std::string, std::function<Value(const Value&)>> operations,
                     std::optional<bool> commutative = std::nullopt);

struct Impl {
  std::string uid;
  Value value;
  std::shared_ptr<std::set<std::string>> dependents;
  Realm isolate;
  std::uint64_t generation = 0;
  std::function<bool()> check;
  std::function<bool(const Value&)> consult;
};
using ImplPtr = std::shared_ptr<Impl>;

using ViewEntry = std::pair<CoeffectKey, ImplPtr>;
using View = std::vector<ViewEntry>;
ImplPtr view_get(const View& view, const CoeffectKey& key);
bool same_view(const std::optional<View>& left, const std::optional<View>& right);

struct LifecycleState {
  enum class Kind { Pending, Loading, Active, Unloading, Failed, Disposed };
  Kind kind = Kind::Pending;
  std::string error;
  View committed;
  Disposer dispose;
  bool has_committed() const {
    return kind == Kind::Loading || kind == Kind::Active || kind == Kind::Unloading;
  }
};
const char* lifecycle_kind_name(LifecycleState::Kind kind);

struct CommittedViewOwner {
  virtual ~CommittedViewOwner() = default;
  virtual LifecycleState state() const = 0;
};

class Fiber;
class FiberSystem;
struct ReflectNode;

struct ProviderBinding {
  CoeffectKey key;
  Realm realm;
  Fiber* provider = nullptr;
  std::shared_ptr<Fiber> provider_ref;
  ImplPtr impl;
  ImplPtr root_impl;
  std::atomic<bool> available{true};
  std::atomic<bool> released{false};
};
using BindingPtr = std::shared_ptr<ProviderBinding>;

struct ProvideOptions {
  std::function<bool()> check;
  std::function<bool(const Value&)> consult;
};

struct FiberSpec {
  std::string uid;
  std::vector<CoeffectKey> inject;
  std::vector<CoeffectKey> provide;
  std::optional<Value> config;
  std::optional<Realm> realm;
  Fiber* parent = nullptr;
  std::map<std::uint64_t, Value> values;
  std::map<std::uint64_t, std::function<bool()>> checks;
  bool auto_provide = true;
  std::function<Effect(class FiberContext&, const std::optional<Value>&)> apply;
  // An asynchronous load starts on refresh and commits on a later refresh or drain.
  std::function<std::future<Effect>(FiberContext&, const std::optional<Value>&)> async_apply;
};

struct GuardTimeoutDiagnostic {
  std::string uid;
  std::uint64_t waited_ms = 0;
  std::vector<std::string> dependents;
};

constexpr const char* kProviderDuplicate = "PROVIDER_DUPLICATE";
constexpr std::uint64_t kDefaultGuardTimeoutMs = 200;

struct ClaimResult {
  BindingPtr binding;
  std::optional<EffectError> error;
  bool ok() const { return binding != nullptr && !error.has_value(); }
};
struct ProvideResult {
  Disposer disposer;
  std::optional<EffectError> error;
  bool ok() const { return !error.has_value(); }
};
struct CreateResult {
  std::shared_ptr<Fiber> fiber;
  std::optional<EffectError> error;
  bool ok() const { return fiber != nullptr && !error.has_value(); }
};
struct DrainResult {
  std::optional<EffectError> error;
  bool ok() const { return !error.has_value(); }
};

class FiberContext {
 public:
  FiberContext(Fiber* fiber, std::shared_ptr<ReflectNode> node);

  const std::string& uid() const;
  EffectHost& host();
  std::shared_ptr<ReflectNode> node() const { return node_; }

  Disposer effect(std::function<Effect(FiberContext&)> callback,
                  std::optional<std::string> label = std::nullopt);
  // Strict get: throws ReflectAccessException carrying the TS error code
  // (UNDECLARED_ACCESS / INACTIVE_ACCESS / CAPABILITY_EXPIRED).
  Value get(const CoeffectKey& key);
  std::optional<Value> get_optional(const CoeffectKey& key);
  Disposer set(const CoeffectKey& key, Value value);
  FiberContext isolate(const CoeffectKey& key,
                       std::optional<Realm> realm = std::nullopt);
  FiberContext intercept(const CoeffectKey& key, Value metadata);
  FiberContext intercept(const CoeffectKey& key,
                         std::function<Value(const Value&)> transform);
  ProvideResult provide(const CoeffectKey& key, Value value,
                        ProvideOptions options = {});

 private:
  Fiber* fiber_ = nullptr;
  std::shared_ptr<ReflectNode> node_;
};

class Fiber : public CommittedViewOwner, public std::enable_shared_from_this<Fiber> {
 public:
  Fiber(FiberSystem* system, FiberSpec spec);
  ~Fiber() override;
  Fiber(const Fiber&) = delete;
  Fiber& operator=(const Fiber&) = delete;

  LifecycleState state() const override { std::lock_guard lock(state_mu_); return state_; }
  LifecycleState::Kind kind() const { std::lock_guard lock(state_mu_); return state_.kind; }
  const std::string& uid() const { return spec_.uid; }
  const FiberSpec& spec() const { return spec_; }
  std::uint64_t revision() const { return revision_; }
  bool inertia_active() const { return transition_active_ || kind() == LifecycleState::Kind::Loading; }
  Realm realm() const { return realm_; }
  const std::optional<View>& target() const { return target_; }
  EffectHost& host() { return *host_; }
  FiberContext context();
  std::shared_ptr<ReflectNode> reflect_node() const { return node_; }
  std::set<Fiber*> children() const { return children_; }
  std::size_t dependents_count() const { return dependents_.size(); }
  bool updating() const { return updating_; }
  // TS exposes target as a public field; external mutation diverts an
  // in-flight load (guard identity check).
  void invalidate_target() { target_.reset(); ++target_generation_; }
  // TS exposes target as a public field; external mutation diverts an
  // in-flight load (guard identity check).

  std::optional<EffectError> refresh();
  std::optional<EffectError> update(std::optional<Value> config = std::nullopt);
  std::optional<EffectError> remove();
  ProvideResult provide(const CoeffectKey& key, Value value, ProvideOptions options = {});

 private:
  friend class FiberSystem;
  friend class FiberContext;
  struct FiberFailure { EffectError error; };

  struct PendingLoad {
    FiberContext context;
    View target;
    std::uint64_t generation;
    std::future<Effect> source;
  };
  std::unique_ptr<PendingLoad> pending_load_;
  std::deque<std::optional<Value>> pending_updates_;
  bool load_ready() const;
  void init();
  std::optional<EffectError> refresh_loop();
  std::optional<EffectError> update_body(std::optional<Value> config);
  std::optional<EffectError> remove_body();
  std::optional<EffectError> reload(const View& target, std::uint64_t generation,
                                    PendingLoad* completed = nullptr);
  std::optional<EffectError> unload();
  std::optional<EffectError> fail_load(EffectError error);
  void commit_dependencies(const View& target);
  void clear_dependencies();
  void release_provided();
  void release_binding(const BindingPtr& binding);
  void finalize_retired_bindings();
  void finalize_disposed();
  bool is_disposed() const { return state_.kind == LifecycleState::Kind::Disposed; }
  bool is_failed() const { return state_.kind == LifecycleState::Kind::Failed; }

  FiberSystem* system_ = nullptr;
  FiberSpec spec_;
  Realm realm_;
  mutable std::mutex state_mu_;
  LifecycleState state_;
  void set_state(LifecycleState next);
  std::optional<View> target_;
  std::uint64_t target_generation_ = 0;
  std::shared_ptr<EffectHost> host_;
  std::shared_ptr<ReflectNode> node_;
  std::set<Fiber*> dependents_;
  std::shared_ptr<std::set<std::string>> committed_dependents_ = std::make_shared<std::set<std::string>>();
  std::set<Fiber*> children_;
  Fiber* parent_ = nullptr;
  std::shared_ptr<Fiber> parent_ref_;  // keeps parent alive for safe teardown
  std::map<std::uint64_t, BindingPtr> provided_;
  std::set<BindingPtr> retired_bindings_;
  std::map<std::uint64_t, BindingPtr> dependencies_;
  bool loaded_ = false;
  bool updating_ = false;
  std::uint64_t revision_ = 0;
  bool remove_requested_ = false;
  std::atomic<bool> transition_active_{false};
  bool refresh_queued_ = false;
  bool removing_ = false;
  std::optional<EffectError> remove_result_;
};

struct FiberSystemOptions {
  EffectObserver* observer = nullptr;
  std::optional<std::uint64_t> guard_timeout_ms;
};

class FiberSystem {
 public:
  explicit FiberSystem(FiberSystemOptions options = {});
  FiberSystem(const FiberSystem&) = delete;
  FiberSystem& operator=(const FiberSystem&) = delete;

  Realm default_realm() const { return default_realm_; }
  std::uint64_t guard_timeout_ms() const { return guard_timeout_ms_; }
  EffectObserver* observer() const { return observer_; }
  std::vector<GuardTimeoutDiagnostic> diagnostics() const;
  std::size_t fibers_size() const;
  std::shared_ptr<Fiber> fiber(const std::string& uid) const;

  CreateResult create(FiberSpec spec);
  ClaimResult claim(const CoeffectKey& key, Realm realm, Value value, Fiber* provider,
                    std::function<bool()> check = {},
                    std::function<bool(const Value&)> consult = {});
  void release(const BindingPtr& binding);
  ImplPtr committed_for(const CoeffectKey& key, Realm realm) const;
  std::uint64_t revision_of(const CoeffectKey& key, Realm realm) const;
  void forget(const CoeffectKey& key, Realm realm);
  void dispose_realm(Realm realm);
  BindingPtr active_binding(const CoeffectKey& key, Realm realm) const;
  BindingPtr binding_for_impl(const CoeffectKey& key, Realm realm, const ImplPtr& impl) const;
  std::optional<View> view_for(const std::vector<CoeffectKey>& names, Realm realm,
                               const std::string& except_uid = "") const;
  std::optional<View> view_for(const std::vector<CoeffectKey>& names) const {
    return view_for(names, default_realm_);
  }
  Fiber* provider_of(const CoeffectKey& key, const std::string& except_uid,
                     Realm realm) const;
  void notify(std::optional<std::vector<CoeffectKey>> keys = std::nullopt,
              std::optional<Realm> realm = std::nullopt);
  void track(std::function<std::optional<EffectError>()> op);
  DrainResult drain(std::uint64_t timeout_ms = 1000);
  void record_guard_timeout(GuardTimeoutDiagnostic diagnostic, EffectError error);

 private:
  friend class Fiber;
  void subscribe(Fiber* fiber);
  void unsubscribe(Fiber* fiber);
  void pump_queue();
  std::unique_lock<std::recursive_mutex> lock_system_try();

  EffectObserver* observer_ = nullptr;
  std::uint64_t guard_timeout_ms_ = kDefaultGuardTimeoutMs;
  Realm default_realm_;
  mutable std::recursive_mutex mutex_;
  mutable std::mutex queue_mu_;
  // Root lookups must not wait for a component running under mutex_.
  mutable std::mutex published_mu_;
  std::map<std::string, std::shared_ptr<Fiber>> fibers_;
  std::map<std::uint64_t, std::map<std::uint64_t, BindingPtr>> bindings_;
  std::map<std::uint64_t, std::map<std::uint64_t, BindingPtr>> latest_bindings_;
  std::map<std::uint64_t, std::map<std::uint64_t, std::uint64_t>> revisions_;
  std::map<std::uint64_t, std::map<std::uint64_t, std::set<Fiber*>>> subscribers_;
  std::deque<std::function<std::optional<EffectError>()>> pending_;
  std::vector<EffectError> failures_;
  std::vector<GuardTimeoutDiagnostic> diagnostics_;
  bool pumping_ = false;
};

using Runtime = FiberSystem;

}  // namespace zeta::runtime

