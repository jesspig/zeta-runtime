#include <cmath>
#include <limits>
#include <string>

#include "test_framework.hpp"
#include "zeta/runtime/value.hpp"

using namespace zeta::runtime;

int main() {
  // Null and bool
  CHECK(Value().is_null());
  CHECK_EQ(Value::null().type(), ValueType::Null);
  CHECK_EQ(Value::boolean(true).as_bool(), std::optional<bool>(true));
  CHECK_EQ(Value::boolean(false).as_bool(), std::optional<bool>(false));
  CHECK(!Value::i64(1).as_bool().has_value());

  // Integers keep their variant (DR-03 strict accessors)
  CHECK_EQ(Value::i64(-5).as_i64(), std::optional<std::int64_t>(-5));
  CHECK_EQ(Value::i64(std::numeric_limits<std::int64_t>::min()).as_i64(),
           std::optional<std::int64_t>(std::numeric_limits<std::int64_t>::min()));
  CHECK_EQ(Value::i64(std::numeric_limits<std::int64_t>::max()).as_i64(),
           std::optional<std::int64_t>(std::numeric_limits<std::int64_t>::max()));
  CHECK_EQ(Value::u64(std::numeric_limits<std::uint64_t>::max()).as_u64(),
           std::optional<std::uint64_t>(std::numeric_limits<std::uint64_t>::max()));
  CHECK(!Value::i64(1).as_u64().has_value());
  // R18: u64 factory normalizes in-i64-range values to the i64 variant
  CHECK_EQ(Value::u64(1).type(), ValueType::I64);
  CHECK_EQ(Value::u64(1).as_i64(), std::optional<std::int64_t>(1));
  CHECK(Value::i64(1) == Value::u64(1));
  CHECK_EQ(Value::u64(std::numeric_limits<std::uint64_t>::max()).type(), ValueType::U64);
  CHECK(Value::u64(std::numeric_limits<std::uint64_t>::max()) != Value::i64(-1));

  // Floats
  CHECK_EQ(Value::f64(1.5).as_f64(), std::optional<double>(1.5));
  CHECK_EQ(Value::f64(-0.0).as_f64(), std::optional<double>(-0.0));
  // R18: numeric equality compares by normalized mathematical value
  CHECK(Value::f64(2.0) == Value::i64(2));
  CHECK(Value::f64(2.5) != Value::i64(2));
  CHECK(Value::f64(2.0) == Value::u64(2));
  CHECK(Value::i64(-3) != Value::f64(3.0));

  // Strings and bytes are distinct variants
  CHECK_EQ(*Value::string("hi").as_string(), std::string("hi"));
  CHECK(Value::string("hi") != Value::bytes("hi"));
  const Value hi_bytes = Value::bytes("hi");
  const auto* b = hi_bytes.as_bytes();
  CHECK(b != nullptr && b->size() == 2 && (*b)[0] == std::uint8_t(104));

  // Array order is preserved
  auto arr = Value::array({Value::i64(3), Value::i64(1), Value::i64(2)});
  CHECK_EQ(arr.as_array()->at(0).as_i64(), std::optional<std::int64_t>(3));
  CHECK_EQ(arr.as_array()->at(2).as_i64(), std::optional<std::int64_t>(2));

  // Object order preserved; set replaces in place, appends new keys
  auto obj = Value::object({{"b", Value::i64(1)}, {"a", Value::i64(2)}});
  CHECK_EQ(obj.as_object()->at(0).first, std::string("b"));
  CHECK(obj.set("b", Value::i64(9)));
  CHECK_EQ(obj.as_object()->size(), std::size_t(2));
  CHECK_EQ(obj.as_object()->at(0).first, std::string("b"));
  CHECK_EQ(obj.find("b")->as_i64(), std::optional<std::int64_t>(9));
  CHECK(obj.set("c", Value::i64(3)));
  CHECK_EQ(obj.as_object()->at(2).first, std::string("c"));
  CHECK(obj.erase("a"));
  CHECK(!obj.erase("a"));
  CHECK(obj.find("a") == nullptr);
  CHECK(!Value::i64(1).set("x", Value::null()));
  // R21: object construction dedupes like a JS object (last wins, first slot)
  {
    auto dup = Value::object({{"a", Value::i64(1)}, {"b", Value::i64(9)}, {"a", Value::i64(2)}});
    CHECK_EQ(dup.as_object()->size(), std::size_t(2));
    CHECK_EQ(dup.as_object()->at(0).first, std::string("a"));
    CHECK_EQ(dup.find("a")->as_i64(), std::optional<std::int64_t>(2));
  }

  // Deep copy independence: mutating the copy leaves the source alone
  Value original = Value::object({
      {"list", Value::array({Value::object({{"n", Value::i64(1)}})})},
  });
  Value copy = original;
  copy.as_object_mut()->at(0).second.as_array_mut()->at(0).set("n", Value::i64(42));
  CHECK_EQ(original.find("list")->as_array()->at(0).find("n")->as_i64(),
           std::optional<std::int64_t>(1));
  CHECK_EQ(copy.find("list")->as_array()->at(0).find("n")->as_i64(),
           std::optional<std::int64_t>(42));
  CHECK(original != copy);

  // Equality is structural and variant-aware
  CHECK(Value::array({Value::i64(1)}) == Value::array({Value::i64(1)}));
  CHECK(Value::object({{"x", Value::null()}}) == Value::object({{"x", Value::null()}}));
  CHECK(Value::object({{"x", Value::null()}, {"y", Value::null()}}) !=
        Value::object({{"y", Value::null()}, {"x", Value::null()}}));

  // NaN never equals itself under IEEE equality (documented)
  const double nan = std::numeric_limits<double>::quiet_NaN();
  CHECK(Value::f64(nan) != Value::f64(nan));

  return zrtest::finish();
}

