#include <string>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/fiber.hpp"

using namespace zeta::runtime;

namespace {
struct Recorder {
  std::vector<std::string> log;
  std::vector<std::string> applies;
  int activations = 0;
};

FiberSpec make_spec(const std::string& name, std::vector<Requirement> reqs,
                    Recorder& rec, std::vector<std::string> effect_labels) {
  FiberSpec spec;
  spec.name = name;
  spec.requirements = std::move(reqs);
  spec.on_activate = [&rec, labels = std::move(effect_labels)](FiberContext& ctx) {
    ++rec.activations;
    rec.log.push_back("activate:" + ctx.fiber_name());
    for (const auto& label : labels) {
      const std::string item = label;
      ctx.effect(item,
                 [&rec, item] { rec.applies.push_back(item); rec.log.push_back("+" + item); return true; },
                 [&rec, item] { rec.log.push_back("-" + item); return true; });
    }
  };
  return spec;
}

FiberState state_of(Runtime& rt, FiberId id) { return rt.fiber_info(id)->state; }
}  // namespace

int main() {
  // Satisfy activates, unsatisfied deactivates with reverse rollback
  {
    Runtime rt;
    Recorder rec;
    auto added = rt.add_fiber(make_spec("main",
                                     {Requirement::equals("mode", Value::string("on"))},
                                     rec, {"a", "b"}));
    CHECK(added.ok());
    const FiberId id = *added.id;
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
    CHECK_EQ(rec.activations, 0);
    // No satisfying value yet and the fiber is inactive: no action (Neutral)
    CHECK_EQ(rt.classify_change(id, "mode"), CoeffectClass::Neutral);
    rt.set_coeffect("mode", Value::string("on"));
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    CHECK_EQ(rec.activations, 1);
    CHECK_EQ(rt.fiber_info(id)->registered_effects, std::size_t(2));
    CHECK((rec.log == std::vector<std::string>{"activate:main", "+a", "+b"}));
    rt.set_coeffect("mode", Value::string("off"));
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
    CHECK_EQ(rt.fiber_info(id)->registered_effects, std::size_t(0));
    CHECK((rec.log == std::vector<std::string>{"activate:main", "+a", "+b", "-b", "-a"}));
  }

  // Neutral changes do not disturb an active fiber
  {
    Runtime rt;
    Recorder rec;
    auto added = rt.add_fiber(make_spec("n",
                                     {Requirement::present("cfg")}, rec, {"x"}));
    const FiberId id = *added.id;
    rt.set_coeffect("cfg", Value::i64(1));
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    CHECK_EQ(rec.activations, 1);
    // Unrelated key: neutral, nothing runs
    CHECK_EQ(rt.classify_change(id, "other"), CoeffectClass::Neutral);
    rt.set_coeffect("other", Value::i64(9));
    CHECK_EQ(rec.activations, 1);
    CHECK_EQ((int)rec.log.size(), 2);
    // Presence requirement with a new value: still satisfied, neutral, no restart
    CHECK_EQ(rt.classify_change(id, "cfg"), CoeffectClass::Neutral);
    rt.set_coeffect("cfg", Value::i64(2));
    CHECK_EQ(rec.activations, 1);
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    // Unsatisfied while inactive is also neutral (no spurious activation)
    rt.erase_coeffect("cfg");
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
    const int acts = rec.activations;
    CHECK_EQ(rt.classify_change(id, "cfg"), CoeffectClass::Neutral);
    rt.set_coeffect("unrelated", Value::null());
    CHECK_EQ(rec.activations, acts);
  }

  // Coeffect change that breaks satisfaction classifies Unsatisfied
  {
    Runtime rt;
    Recorder rec;
    rt.set_coeffect("mode", Value::string("on"));
    auto added = rt.add_fiber(make_spec("s",
                                     {Requirement::equals("mode", Value::string("on"))},
                                     rec, {"a"}));
    const FiberId id = *added.id;
    // Already satisfied at registration: coeffect evaluation activates it
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    CHECK_EQ(rec.activations, 1);
    rt.set_coeffect("mode", Value::string("off"));
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
  }

  // AND semantics across multiple requirements
  {
    Runtime rt;
    Recorder rec;
    auto added = rt.add_fiber(make_spec("and",
                                     {Requirement::equals("a", Value::i64(1)),
                                      Requirement::present("b")},
                                     rec, {"e"}));
    const FiberId id = *added.id;
    rt.set_coeffect("a", Value::i64(1));
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
    rt.set_coeffect("b", Value::boolean(false));
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    rt.erase_coeffect("b");
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
  }

  // Rollback failure freezes the fiber; release performs manual disposal
  {
    Runtime rt;
    Recorder rec;
    FiberSpec spec;
    spec.name = "fragile";
    spec.requirements = {Requirement::present("go")};
    spec.on_activate = [&rec](FiberContext& ctx) {
      ++rec.activations;
      ctx.effect("ok1", [&rec] { rec.log.push_back("+ok1"); return true; },
                 [&rec] { rec.log.push_back("-ok1"); return true; });
      ctx.effect("bad", [&rec] { rec.log.push_back("+bad"); return true; },
                 [&rec] { rec.log.push_back("-bad"); return false; });
      ctx.effect("ok2", [&rec] { rec.log.push_back("+ok2"); return true; },
                 [&rec] { rec.log.push_back("-ok2"); return true; });
    };
    auto added = rt.add_fiber(std::move(spec));
    const FiberId id = *added.id;
    rt.set_coeffect("go", Value::null());
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    rt.erase_coeffect("go");
    CHECK_EQ(state_of(rt, id), FiberState::Frozen);
    // reverse order attempted all: ok2 and ok1 removed, bad retained
    CHECK((rec.log == std::vector<std::string>{"+ok1", "+bad", "+ok2", "-ok2", "-bad", "-ok1"}));
    CHECK_EQ(rt.fiber_info(id)->registered_effects, std::size_t(1));
    // Frozen rejects reactivation
    const int acts = rec.activations;
    rt.set_coeffect("go", Value::null());
    CHECK_EQ(state_of(rt, id), FiberState::Frozen);
    CHECK_EQ(rec.activations, acts);
    // Removal refused while frozen
    CHECK(!rt.remove_fiber(id));
    // Manual disposal discards the retained inverse without running it
    const std::size_t log_size = rec.log.size();
    auto rel = rt.release_fiber(id);
    CHECK(rel.ok);
    CHECK_EQ(rel.discarded, std::size_t(1));
    CHECK_EQ(rec.log.size(), log_size);
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
    CHECK_EQ(rt.fiber_info(id)->registered_effects, std::size_t(0));
    // After disposal a satisfying change may activate again
    rt.set_coeffect("go", Value::null());
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    CHECK_EQ(rec.activations, acts + 1);
  }

  // Apply failure during activation rolls back earlier effects only
  {
    Runtime rt;
    std::vector<std::string> log;
    FiberSpec spec;
    spec.name = "applyfail";
    spec.requirements = {Requirement::present("go")};
    spec.on_activate = [&log](FiberContext& ctx) {
      ctx.effect("first", [&log] { log.push_back("+first"); return true; },
                 [&log] { log.push_back("-first"); return true; });
      const bool second = ctx.effect("second", [&log] { log.push_back("+second"); return false; },
                 [&log] { log.push_back("-second"); return true; });
      CHECK(!second);
      const bool third = ctx.effect("third", [&log] { log.push_back("+third"); return true; },
                 [&log] { log.push_back("-third"); return true; });
      CHECK(!third);  // no applies after the failed activation point
    };
    auto added = rt.add_fiber(std::move(spec));
    const FiberId id = *added.id;
    rt.set_coeffect("go", Value::null());
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
    CHECK_EQ(rt.fiber_info(id)->registered_effects, std::size_t(0));
    CHECK((log == std::vector<std::string>{"+first", "+second", "-first"}));
  }

  // Throwing activation callback: rollback, no exception escapes
  {
    Runtime rt;
    std::vector<std::string> log;
    FiberSpec spec;
    spec.name = "thrower";
    spec.requirements = {Requirement::present("go")};
    spec.on_activate = [&log](FiberContext& ctx) {
      ctx.effect("e", [&log] { log.push_back("+e"); return true; },
                 [&log] { log.push_back("-e"); return true; });
      throw 42;
    };
    auto added = rt.add_fiber(std::move(spec));
    const FiberId id = *added.id;
    rt.set_coeffect("go", Value::null());
    CHECK_EQ(state_of(rt, id), FiberState::Inactive);
    CHECK((log == std::vector<std::string>{"+e", "-e"}));
  }

  // Interleaving independence: deactivating one fiber leaves the other intact
  {
    Runtime rt;
    Recorder ra;
    Recorder rb;
    auto a = rt.add_fiber(make_spec("A", {Requirement::equals("ka", Value::i64(1))}, ra, {"a1", "a2"}));
    auto b = rt.add_fiber(make_spec("B", {Requirement::equals("kb", Value::i64(1))}, rb, {"b1", "b2"}));
    rt.set_coeffect("ka", Value::i64(1));
    rt.set_coeffect("kb", Value::i64(1));
    CHECK_EQ(rt.active_count(), std::size_t(2));
    rt.set_coeffect("ka", Value::i64(0));  // deactivate A only
    CHECK_EQ(state_of(rt, *a.id), FiberState::Inactive);
    CHECK_EQ(state_of(rt, *b.id), FiberState::Active);
    CHECK_EQ(rt.fiber_info(*b.id)->registered_effects, std::size_t(2));
    CHECK((ra.log == std::vector<std::string>{"activate:A", "+a1", "+a2", "-a2", "-a1"}));
    CHECK((rb.log == std::vector<std::string>{"activate:B", "+b1", "+b2"}));
    rt.set_coeffect("kb", Value::i64(0));
    CHECK((rb.log == std::vector<std::string>{"activate:B", "+b1", "+b2", "-b2", "-b1"}));
    CHECK_EQ(rt.active_count(), std::size_t(0));
  }

  // remove_fiber rolls back active fibers and refuses unknown ids
  {
    Runtime rt;
    Recorder rec;
    auto added = rt.add_fiber(make_spec("rm", {Requirement::present("go")}, rec, {"e"}));
    const FiberId id = *added.id;
    rt.set_coeffect("go", Value::null());
    CHECK(rt.remove_fiber(id));
    CHECK(!rt.fiber_info(id).has_value());
    CHECK((rec.log == std::vector<std::string>{"activate:rm", "+e", "-e"}));
    CHECK(!rt.remove_fiber(id));
    CHECK(!rt.remove_fiber(9999));
  }

  // Registration validation
  {
    Runtime rt;
    Recorder rec;
    auto empty_name = rt.add_fiber(make_spec("", {}, rec, {}));
    CHECK(!empty_name.ok());
    auto bad_key = rt.add_fiber(make_spec("x", {Requirement::present("")}, rec, {}));
    CHECK(!bad_key.ok());
    CHECK_EQ(rt.size(), std::size_t(0));
    auto rel_unknown = rt.release_fiber(4242);
    CHECK(!rel_unknown.ok);
    CHECK_EQ(rt.classify_change(4242, "anything"), CoeffectClass::Neutral);
  }

  // Reentrant set_coeffect during activation does not deadlock or corrupt
  {
    Runtime rt;
    Recorder rec;
    FiberSpec spec = make_spec("re", {Requirement::present("go")}, rec, {"e"});
    const auto inner = spec.on_activate;
    spec.on_activate = [&rt, inner](FiberContext& ctx) {
      rt.set_coeffect("side", Value::i64(1));
      inner(ctx);
    };
    auto added = rt.add_fiber(std::move(spec));
    const FiberId id = *added.id;
    rt.set_coeffect("go", Value::null());
    CHECK_EQ(state_of(rt, id), FiberState::Active);
    CHECK(rt.coeffect("side").has_value());
    CHECK_EQ(rec.activations, 1);
  }

  // Satisfied classification is observable during deferred reentrant evaluation:
  // the inner set_coeffect is pending while the outer activation runs, so the
  // dependent fiber is met-but-not-yet-active at classification time.
  {
    Runtime rt;
    Recorder rb;
    auto b = rt.add_fiber(make_spec("B", {Requirement::present("kb")}, rb, {"be"}));
    CoeffectClass seen = CoeffectClass::Neutral;
    bool seen_set = false;
    FiberSpec spec;
    spec.name = "A";
    spec.requirements = {Requirement::present("ga")};
    spec.on_activate = [&](FiberContext& ctx) {
      rt.set_coeffect("kb", Value::null());
      seen = rt.classify_change(*b.id, "kb");
      seen_set = true;
      ctx.effect("ae", [] { return true; }, [] { return true; });
    };
    auto a = rt.add_fiber(std::move(spec));
    rt.set_coeffect("ga", Value::null());
    CHECK(seen_set);
    CHECK_EQ(seen, CoeffectClass::Satisfied);
    CHECK_EQ(state_of(rt, *a.id), FiberState::Active);
    CHECK_EQ(state_of(rt, *b.id), FiberState::Active);  // pending evaluation ran B
  }

  // Deferred nested changes evaluate FIFO in call order (kc before kb):
  {
    Runtime rt;
    std::vector<std::string> order;
    auto mk = [&](const char* nm, const char* key) {
      FiberSpec spec;
      spec.name = nm;
      spec.requirements = {Requirement::present(key)};
      spec.on_activate = [&order, nm](FiberContext& ctx) {
        order.push_back(nm);
        ctx.effect("e", [] { return true; }, [] { return true; });
      };
      return rt.add_fiber(std::move(spec));
    };
    auto b = mk("B", "kb");
    auto c = mk("C", "kc");
    FiberSpec spec;
    spec.name = "A";
    spec.requirements = {Requirement::present("ga")};
    spec.on_activate = [&rt](FiberContext& ctx) {
      rt.set_coeffect("kc", Value::null());  // queued first
      rt.set_coeffect("kb", Value::null());  // queued second
      ctx.effect("ae", [] { return true; }, [] { return true; });
    };
    auto a = rt.add_fiber(std::move(spec));
    rt.set_coeffect("ga", Value::null());
    CHECK((order == std::vector<std::string>{"C", "B"}));
    CHECK_EQ(state_of(rt, *a.id), FiberState::Active);
    CHECK_EQ(state_of(rt, *b.id), FiberState::Active);
    CHECK_EQ(state_of(rt, *c.id), FiberState::Active);
  }

  // Fiber without requirements activates on registration (vacuous satisfaction)
  {
    Runtime rt;
    Recorder rec;
    auto added = rt.add_fiber(make_spec("free", {}, rec, {"e"}));
    CHECK_EQ(state_of(rt, *added.id), FiberState::Active);
  }

  return zrtest::finish();
}

