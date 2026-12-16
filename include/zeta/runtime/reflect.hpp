#pragma once

// Reflect module (translation of TS reflect.ts, R7): node chains with
// per-key realm isolation, committed views, store/intercept/metadata
// layers, resolver delegation, and strict/non-strict access gates with
// the UNDECLARED_ACCESS / INACTIVE_ACCESS / CAPABILITY_EXPIRED codes.
// Reads resolve: fiber committed view, then resolvers, then (for get)
// node stores and committed entries down the chain, stopping at the
// first isolate boundary. Interceptors transform values root-first on
// delivery; metadata merges root-first and feeds Impl consult gates.
// The proxy surface reads committed views only (bare stores hidden).

#include <atomic>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "zeta/runtime/fiber.hpp"

namespace zeta::runtime {

struct ReflectSymbol { const char* name; };
inline constexpr ReflectSymbol kSymbolStore{"@@store"};
inline constexpr ReflectSymbol kSymbolIsolate{"@@isolate"};
inline constexpr ReflectSymbol kSymbolIntercept{"@@intercept"};
inline constexpr ReflectSymbol kSymbolMetadata{"@@metadata"};
inline constexpr ReflectSymbol kSymbolRealm{"@@realm"};
inline constexpr ReflectSymbol kSymbolResolve{"@@resolve"};
inline constexpr ReflectSymbol kSymbolFiber{"@@fiber"};

inline constexpr const char* kUndeclaredAccess = "UNDECLARED_ACCESS";
inline constexpr const char* kInactiveAccess = "INACTIVE_ACCESS";
inline constexpr const char* kCapabilityExpired = "CAPABILITY_EXPIRED";

class ReflectAccessException : public std::exception {
 public:
  explicit ReflectAccessException(std::string code) : code_(std::move(code)) {}
  const char* what() const noexcept override { return code_.c_str(); }
  const std::string& code() const { return code_; }

 private:
  std::string code_;
};

struct ReflectResult {
  std::optional<Value> value;
  std::optional<std::string> error_code;
  bool ok() const { return !error_code.has_value(); }
};

struct ReflectNode {
  std::string uid;
  std::shared_ptr<ReflectNode> parent;
  std::set<std::uint64_t> declared;
  std::map<std::uint64_t, CoeffectKey> keys;
  std::map<std::uint64_t, std::pair<CoeffectKey, ImplPtr>> committed;
  std::map<std::uint64_t, Value> store;
  std::map<std::uint64_t, Realm> isolate;
  std::map<std::uint64_t, std::function<Value(const Value&)>> intercept;
  std::map<std::uint64_t, Value> metadata;
  Realm realm;
  std::function<std::optional<ImplPtr>(const CoeffectKey&, Realm)> resolve;
  CommittedViewOwner* fiber_owner = nullptr;
};

std::shared_ptr<ReflectNode> create_node(std::string uid,
                                         std::shared_ptr<ReflectNode> parent,
                                         const std::vector<CoeffectKey>& declared);
void bind_realm(const std::shared_ptr<ReflectNode>& node, Realm realm);
void bind_resolver(const std::shared_ptr<ReflectNode>& node,
                   std::function<std::optional<ImplPtr>(const CoeffectKey&, Realm)> resolver);
void bind_fiber(const std::shared_ptr<ReflectNode>& node, CommittedViewOwner* owner);

void commit(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key, Value value,
            std::optional<Realm> realm = std::nullopt,
            std::function<bool()> check = {},
            std::shared_ptr<std::set<std::string>> dependents = nullptr);

std::shared_ptr<ReflectNode> isolate(const std::shared_ptr<ReflectNode>& node,
                                     const CoeffectKey& key, Realm realm);
std::shared_ptr<ReflectNode> intercept(const std::shared_ptr<ReflectNode>& node,
                                       const CoeffectKey& key,
                                       std::function<Value(const Value&)> transform);
std::shared_ptr<ReflectNode> intercept(const std::shared_ptr<ReflectNode>& node,
                                       const CoeffectKey& key, Value metadata);

Realm key_realm(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key);
std::optional<Value> metadata_of(const std::shared_ptr<ReflectNode>& node,
                                 const CoeffectKey& key);
std::optional<CoeffectKey> find_key(const std::shared_ptr<ReflectNode>& node,
                                    std::uint64_t symbol);

ReflectResult get(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key,
                  bool strict = true);
ReflectResult get_committed(const std::shared_ptr<ReflectNode>& node,
                            const CoeffectKey& key, bool strict = true);
Disposer reflect_set(const std::shared_ptr<ReflectNode>& node, const CoeffectKey& key,
                     Value value);

class ReflectProxy {
 public:
  explicit ReflectProxy(std::shared_ptr<ReflectNode> node) : node_(std::move(node)) {}
  const std::shared_ptr<ReflectNode>& node() const { return node_; }
  // Committed-only read; throws ReflectAccessException on any gate miss.
  Value get(const CoeffectKey& key) const;
  Disposer set(const CoeffectKey& key, Value value) const;

 private:
  std::shared_ptr<ReflectNode> node_;
};
ReflectProxy create_proxy(std::shared_ptr<ReflectNode> node);

}  // namespace zeta::runtime

