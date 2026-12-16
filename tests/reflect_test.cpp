#include <string>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/reflect.hpp"

using namespace zeta::runtime;

namespace {
CoeffectKey svc_key() { return make_key("svc"); }
struct FakeOwner : CommittedViewOwner {
  LifecycleState current;
  LifecycleState state() const override { return current; }
};
}  // namespace

int main() {
  const auto svc = svc_key();

  // 未声明访问：strict 抛 UNDECLARED_ACCESS，非 strict 返回空
  {
    auto node = create_node("root", nullptr, {});
    auto strict = get(node, svc, true);
    CHECK(!strict.ok());
    if (strict.error_code) CHECK_EQ(*strict.error_code, std::string(kUndeclaredAccess));
    auto lax = get(node, svc, false);
    CHECK(lax.ok());
    CHECK(!lax.value.has_value());
  }

  // 声明但未提交：INACTIVE_ACCESS
  {
    auto node = create_node("root", nullptr, {svc});
    auto strict = get(node, svc, true);
    CHECK(!strict.ok());
    if (strict.error_code) CHECK_EQ(*strict.error_code, std::string(kInactiveAccess));
  }

  // isolate realm 独立绑定，不串父链；set 的 disposer 恢复原状
  {
    auto parent = create_node("parent", nullptr, {svc});
    commit(parent, svc, Value::string("parent"));
    const Realm realm_b = make_realm("realm-b");
    auto derived = isolate(parent, svc, realm_b);
    CHECK(get(parent, svc).ok());
    CHECK_EQ(*get(parent, svc).value, Value::string("parent"));
    auto blocked = get(derived, svc, true);
    CHECK(!blocked.ok());
    if (blocked.error_code) CHECK_EQ(*blocked.error_code, std::string(kInactiveAccess));
    auto restore = reflect_set(derived, svc, Value::string("child"));
    CHECK_EQ(*get(derived, svc).value, Value::string("child"));
    CHECK_EQ(*get(parent, svc).value, Value::string("parent"));
    (void)restore();
    CHECK(!get(derived, svc, true).ok());
  }

  // intercept 变换读时生效且不改变 committed
  {
    auto parent = create_node("parent", nullptr, {svc});
    commit(parent, svc, Value::string("base"));
    const std::size_t before = parent->committed.size();
    auto derived = intercept(parent, svc, [](const Value& v) {
      return Value::string(*v.as_string() + ":tagged");
    });
    CHECK_EQ(*get(derived, svc).value, Value::string("base:tagged"));
    CHECK_EQ(parent->committed.size(), before);
  }

  // Proxy 沿父链解析 committed，set override 后 restore 回父值
  {
    auto parent = create_node("parent", nullptr, {svc});
    commit(parent, svc, Value::string("base"));
    auto child = create_node("child", parent, {svc});
    auto proxy = create_proxy(child);
    bool threw = false;
    try { (void)proxy.get(svc); } catch (...) { threw = true; }
    // child 无 committed 也无 store：proxy 走 committedOnly 沿链命中父 committed 不是 expo…
    CHECK(!threw);
    auto restore = reflect_set(child, svc, Value::string("override"));
    CHECK_EQ(*get(child, svc).value, Value::string("override"));
    CHECK_EQ(*get(parent, svc).value, Value::string("base"));
    (void)restore();
    CHECK_EQ(*get(child, svc).value, Value::string("base"));
  }

  // check 转假后 strict 抛 CAPABILITY_EXPIRED，非 strict 返回空
  {
    auto node = create_node("root", nullptr, {svc});
    bool valid = true;
    commit(node, svc, Value::string("secret"), std::nullopt, [&] { return valid; });
    CHECK_EQ(*get(node, svc).value, Value::string("secret"));
    valid = false;
    auto strict = get(node, svc, true);
    CHECK(!strict.ok());
    if (strict.error_code) CHECK_EQ(*strict.error_code, std::string(kCapabilityExpired));
    CHECK(!get(node, svc, false).value.has_value());
  }

  // commit 的 dependents 集合可由调用方共享登记
  {
    auto node = create_node("root", nullptr, {svc});
    auto dependents = std::make_shared<std::set<std::string>>();
    commit(node, svc, Value::string("v"), std::nullopt, {}, dependents);
    dependents->insert("consumer-1");
    const auto it = node->committed.find(svc.symbol);
    CHECK(it != node->committed.end());
    if (it != node->committed.end()) CHECK(it->second.second->dependents->count("consumer-1"));
  }

  // Proxy 对未声明 symbol 抛 UNDECLARED_ACCESS
  {
    auto node = create_node("root", nullptr, {svc});
    commit(node, svc, Value::string("v"));
    auto proxy = create_proxy(node);
    CHECK_EQ(proxy.get(svc), Value::string("v"));
    const auto alien = make_key("undeclared");
    bool threw = false;
    try { (void)proxy.get(alien); } catch (const ReflectAccessException& e) { threw = e.code() == kUndeclaredAccess; }
    CHECK(threw);
  }

  // getCommitted 门禁：裸 store 不可见（proxy 同口径）
  {
    auto node = create_node("root", nullptr, {svc});
    auto proxy = create_proxy(node);
    auto restore = reflect_set(node, svc, Value::string("raw-store"));
    CHECK_EQ(*get(node, svc).value, Value::string("raw-store"));
    auto committed_only = get_committed(node, svc, true);
    CHECK(!committed_only.ok());
    if (committed_only.error_code) CHECK_EQ(*committed_only.error_code, std::string(kInactiveAccess));
    bool threw = false;
    try { (void)proxy.get(svc); } catch (const ReflectAccessException&) { threw = true; }
    CHECK(threw);
    (void)restore();
    commit(node, svc, Value::string("committed"));
    CHECK_EQ(*get_committed(node, svc).value, Value::string("committed"));
    CHECK_EQ(proxy.get(svc), Value::string("committed"));
  }

  // keyRealm 按键隔离；resolver 按 realm 解析其他键
  {
    const auto other = make_key("other");
    auto parent = create_node("parent", nullptr, {svc, other});
    const Realm root_realm = make_realm("root-realm");
    const Realm child_realm = make_realm("child-realm");
    bind_realm(parent, root_realm);
    auto root_impl = std::make_shared<Impl>();
    root_impl->uid = "root-provider";
    root_impl->value = Value::string("root-other");
    root_impl->dependents = std::make_shared<std::set<std::string>>();
    root_impl->isolate = root_realm;
    bind_resolver(parent, [&](const CoeffectKey& candidate, Realm realm) -> std::optional<ImplPtr> {
      if (candidate.symbol == other.symbol && realm == root_realm) return root_impl;
      return std::nullopt;
    });
    auto derived = isolate(parent, svc, child_realm);
    CHECK(key_realm(derived, svc) == child_realm);
    CHECK(key_realm(derived, other) == root_realm);
    auto blocked = get(derived, svc, true);
    CHECK(!blocked.ok());
    if (blocked.error_code) CHECK_EQ(*blocked.error_code, std::string(kInactiveAccess));
    CHECK_EQ(*get(derived, other).value, Value::string("root-other"));
  }

  // Impl generation 可观察；object metadata 参与 consult 门禁；transform 与 metadata 分立
  {
    auto node = create_node("root", nullptr, {svc});
    bool allowed = true;
    std::optional<Value> consulted;
    auto impl = std::make_shared<Impl>();
    impl->uid = "provider";
    impl->value = Value::string("service");
    impl->dependents = std::make_shared<std::set<std::string>>();
    impl->isolate = make_realm("realm");
    impl->generation = 7;
    impl->consult = [&](const Value& metadata) { consulted = metadata; return allowed; };
    node->committed[svc.symbol] = {svc, impl};
    node->keys[svc.symbol] = svc;
    CHECK_EQ(impl->generation, std::uint64_t(7));
    CHECK_EQ(*get(node, svc).value, Value::string("service"));
    CHECK(!consulted.has_value());
    auto scoped = intercept(node, svc, Value::object({{"allow", Value::boolean(true)}}));
    auto merged = metadata_of(scoped, svc);
    CHECK(merged.has_value());
    if (merged) CHECK_EQ(*merged->find("allow"), Value::boolean(true));
    CHECK_EQ(*get(scoped, svc).value, Value::string("service"));
    CHECK(consulted.has_value());
    allowed = false;
    auto denied = get(scoped, svc, true);
    CHECK(!denied.ok());
    if (denied.error_code) CHECK_EQ(*denied.error_code, std::string(kCapabilityExpired));
    auto transformed = intercept(node, svc, [](const Value& v) {
      return Value::string(*v.as_string() + "!");
    });
    CHECK(!metadata_of(transformed, svc).has_value());
    CHECK_EQ(*get(transformed, svc).value, Value::string("service!"));
  }

  // bindFiber owner 的 committed 优先于链上 store（committedOnly 口径）
  {
    auto node = create_node("root", nullptr, {svc});
    FakeOwner owner;
    bind_fiber(node, &owner);
    auto impl = std::make_shared<Impl>();
    impl->uid = "owner";
    impl->value = Value::string("owned");
    impl->dependents = std::make_shared<std::set<std::string>>();
    owner.current.kind = LifecycleState::Kind::Active;
    owner.current.committed = {{svc, impl}};
    CHECK_EQ(*get_committed(node, svc).value, Value::string("owned"));
    owner.current = LifecycleState{};
    CHECK(!get_committed(node, svc, true).ok());
  }

  return zrtest::finish();
}

