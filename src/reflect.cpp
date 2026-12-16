#include "zeta/runtime/reflect.hpp"

#include <algorithm>

namespace zeta::runtime {
namespace {
std::atomic<std::uint64_t>& generation_seed() {
  static std::atomic<std::uint64_t> seed{0};
  return seed;
}
std::vector<std::shared_ptr<ReflectNode>> chain_of(const std::shared_ptr<ReflectNode>& node) {
  std::vector<std::shared_ptr<ReflectNode>> chain;
  for (auto cur = node; cur; cur = cur->parent) chain.push_back(cur);
  return chain;
}
enum class LookupKind { Value, Expired, Inactive, Undeclared };
struct Lookup {
  LookupKind kind = LookupKind::Inactive;
  Value value;
  bool declared = false;
};
Lookup read_lookup(const ImplPtr& impl,
                   const std::vector<std::shared_ptr<ReflectNode>>& chain,
                   const CoeffectKey& key) {
  Lookup out;
  if (!impl) { out.kind = LookupKind::Inactive; return out; }
  if (impl->check && !impl->check()) { out.kind = LookupKind::Expired; return out; }
  if (auto metadata = metadata_of(chain[0], key)) {
    if (impl->consult && !impl->consult(*metadata)) {
      out.kind = LookupKind::Expired;
      return out;
    }
  }
  out.kind = LookupKind::Value;
  out.value = impl->value;
  return out;
}
Lookup lookup(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key,
              bool committed_only) {
  const auto chain = chain_of(node);
  bool declared = false;
  for (const auto& item : chain) {
    if (item->declared.count(key.symbol) || item->keys.count(key.symbol)) declared = true;
  }
  Lookup result;
  result.kind = LookupKind::Inactive;
  result.declared = declared;
  bool have_result = false;
  CommittedViewOwner* owner = nullptr;
  for (const auto& item : chain) {
    if (item->fiber_owner) { owner = item->fiber_owner; break; }
  }
  const Realm realm = key_realm(node, key);
  if (owner) {
    const LifecycleState state = owner->state();
    if (state.has_committed()) {
      if (auto own = view_get(state.committed, key)) {
        result = read_lookup(own, chain, key);
        have_result = true;
      }
    }
  }
  if (!have_result || result.kind == LookupKind::Inactive) {
    for (const auto& item : chain) {
      if (!item->resolve) continue;
      Lookup resolved = read_lookup(item->resolve(key, realm).value_or(nullptr), chain, key);
      if (resolved.kind != LookupKind::Inactive) {
        result = resolved;
        have_result = true;
        break;
      }
    }
  }
  if (!have_result || result.kind == LookupKind::Inactive) {
    for (const auto& item : chain) {
      if (!committed_only && item->store.count(key.symbol)) {
        auto synthetic = std::make_shared<Impl>();
        synthetic->uid = item->uid;
        synthetic->value = item->store.at(key.symbol);
        synthetic->dependents = std::make_shared<std::set<std::string>>();
        synthetic->isolate = realm;
        synthetic->generation = 0;
        result = read_lookup(synthetic, chain, key);
        have_result = true;
        break;
      }
      if (item->isolate.count(key.symbol)) break;
      const auto it = item->committed.find(key.symbol);
      if (it != item->committed.end()) {
        result = read_lookup(it->second.second, chain, key);
        have_result = true;
        break;
      }
    }
  }
  if (!have_result) {
    result.kind = declared ? LookupKind::Inactive : LookupKind::Undeclared;
  }
  result.declared = declared;
  return result;
}
Value apply_interceptors(const std::vector<std::shared_ptr<ReflectNode>>& chain,
                         const CoeffectKey& key, const Value& initial) {
  Value value = initial;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    const auto found = (*it)->intercept.find(key.symbol);
    if (found != (*it)->intercept.end() && found->second) value = found->second(value);
  }
  return value;
}
ReflectResult deliver(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key,
                      const Lookup& result, bool strict) {
  ReflectResult out;
  if (result.kind == LookupKind::Value) {
    out.value = apply_interceptors(chain_of(node), key, result.value);
    return out;
  }
  if (!strict) return out;
  if (result.kind == LookupKind::Expired) out.error_code = kCapabilityExpired;
  else if (result.kind == LookupKind::Undeclared || !result.declared) out.error_code = kUndeclaredAccess;
  else out.error_code = kInactiveAccess;
  return out;
}
}  // namespace

std::shared_ptr<ReflectNode> create_node(std::string uid,
                                         std::shared_ptr<ReflectNode> parent,
                                         const std::vector<CoeffectKey>& declared) {
  auto node = std::make_shared<ReflectNode>();
  node->uid = std::move(uid);
  node->parent = std::move(parent);
  for (const auto& item : declared) {
    node->declared.insert(item.symbol);
    node->keys[item.symbol] = item;
  }
  node->realm = make_realm("realm:" + node->uid);
  return node;
}

void bind_realm(const std::shared_ptr<ReflectNode>& node, Realm realm) { node->realm = realm; }
void bind_resolver(const std::shared_ptr<ReflectNode>& node,
                   std::function<std::optional<ImplPtr>(const CoeffectKey&, Realm)> resolver) {
  node->resolve = std::move(resolver);
}
void bind_fiber(const std::shared_ptr<ReflectNode>& node, CommittedViewOwner* owner) {
  node->fiber_owner = owner;
}

void commit(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key, Value value,
            std::optional<Realm> realm, std::function<bool()> check,
            std::shared_ptr<std::set<std::string>> dependents) {
  auto impl = std::make_shared<Impl>();
  impl->uid = node->uid;
  impl->value = std::move(value);
  impl->dependents = dependents ? std::move(dependents) : std::make_shared<std::set<std::string>>();
  impl->isolate = realm.has_value() ? *realm : make_realm("default");
  impl->generation = generation_seed().fetch_add(1) + 1;
  impl->check = std::move(check);
  node->committed[key.symbol] = {key, impl};
  node->keys[key.symbol] = key;
}

std::shared_ptr<ReflectNode> isolate(const std::shared_ptr<ReflectNode>& node,
                                     const CoeffectKey& key, Realm realm) {
  auto derived = create_node(node->uid + ":isolate:" + realm.to_string(), node, {key});
  derived->isolate[key.symbol] = realm;
  bind_realm(derived, node->realm);
  return derived;
}

std::shared_ptr<ReflectNode> intercept(const std::shared_ptr<ReflectNode>& node,
                                       const CoeffectKey& key,
                                       std::function<Value(const Value&)> transform) {
  auto derived = create_node(node->uid + ":intercept", node, {key});
  derived->intercept[key.symbol] = std::move(transform);
  bind_realm(derived, node->realm);
  return derived;
}
std::shared_ptr<ReflectNode> intercept(const std::shared_ptr<ReflectNode>& node,
                                       const CoeffectKey& key, Value metadata) {
  auto derived = create_node(node->uid + ":intercept", node, {key});
  derived->metadata[key.symbol] = std::move(metadata);
  bind_realm(derived, node->realm);
  return derived;
}

Realm key_realm(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key) {
  for (auto cur = node; cur; cur = cur->parent) {
    const auto it = cur->isolate.find(key.symbol);
    if (it != cur->isolate.end()) return it->second;
  }
  auto root = node;
  while (root->parent) root = root->parent;
  return root->realm;
}

std::optional<Value> metadata_of(const std::shared_ptr<ReflectNode>& node,
                                 const CoeffectKey& key) {
  const auto chain = chain_of(node);
  std::optional<Value> merged;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    const auto found = (*it)->metadata.find(key.symbol);
    if (found == (*it)->metadata.end()) continue;
    if (!found->second.is_object()) continue;
    if (!merged.has_value()) merged = Value::object({});
    for (const auto& kv : *found->second.as_object()) merged->set(kv.first, kv.second);
  }
  return merged;
}

std::optional<CoeffectKey> find_key(const std::shared_ptr<ReflectNode>& node,
                                    std::uint64_t symbol) {
  for (const auto& item : chain_of(node)) {
    const auto it = item->keys.find(symbol);
    if (it != item->keys.end()) return it->second;
  }
  return std::nullopt;
}

ReflectResult get(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key, bool strict) {
  return deliver(node, key, lookup(node, key, false), strict);
}
ReflectResult get_committed(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key,
                            bool strict) {
  return deliver(node, key, lookup(node, key, true), strict);
}

Disposer reflect_set(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key,
                     Value value) {
  const bool had = node->store.count(key.symbol) > 0;
  Value previous;
  if (had) previous = node->store.at(key.symbol);
  node->store[key.symbol] = std::move(value);
  node->keys[key.symbol] = key;
  return [node, key, had, previous]() -> std::optional<EffectError> {
    if (had) node->store[key.symbol] = previous;
    else node->store.erase(key.symbol);
    return std::nullopt;
  };
}

Value ReflectProxy::get(const CoeffectKey& key) const {
  const auto found = find_key(node_, key.symbol);
  if (!found) throw ReflectAccessException(kUndeclaredAccess);
  auto result = get_committed(node_, *found, true);
  if (result.error_code) throw ReflectAccessException(*result.error_code);
  return *result.value;
}
Disposer ReflectProxy::set(const CoeffectKey& key, Value value) const {
  const auto found = find_key(node_, key.symbol);
  if (!found) throw ReflectAccessException(kUndeclaredAccess);
  return reflect_set(node_, *found, std::move(value));
}
ReflectProxy create_proxy(std::shared_ptr<ReflectNode> node) {
  return ReflectProxy(std::move(node));
}

}  // namespace zeta::runtime

