#include <limits>
#include <string>

#include "test_framework.hpp"
#include "zeta/runtime/json.hpp"

using namespace zeta::runtime;

namespace {
bool parses_to(std::string_view in, const Value& want) {
  auto r = parse_json(in);
  if (!r.ok()) {
    std::cerr << "parse failed for " << in << ": "
              << (r.error ? r.error->message : std::string("?")) << " @"
              << (r.error ? r.error->offset : 0) << "\n";
    return false;
  }
  return *r.value == want;
}
std::string renders(const Value& v) {
  auto r = serialize_json(v);
  return r.ok() ? *r.text : std::string("<error>");
}
void roundtrip(const Value& v) {
  auto s = serialize_json(v);
  CHECK(s.ok());
  if (!s.ok()) return;
  auto p = parse_json(*s.text);
  CHECK(p.ok());
  if (p.ok()) CHECK_EQ(*p.value, v);
}
}  // namespace

int main() {
  // Scalars
  CHECK(parses_to("null", Value::null()));
  CHECK(parses_to("true", Value::boolean(true)));
  CHECK(parses_to(" false ", Value::boolean(false)));
  CHECK(parses_to("\"hi\"", Value::string("hi")));
  CHECK(parses_to("[]", Value::array({})));
  CHECK(parses_to("{}", Value::object({})));

  // Number calibre (DR-03): fit i64, else u64, fraction or exponent is f64
  CHECK(parses_to("0", Value::i64(0)));
  CHECK(parses_to("-0", Value::i64(0)));
  CHECK(parses_to("9223372036854775807", Value::i64(std::numeric_limits<std::int64_t>::max())));
  CHECK(parses_to("-9223372036854775808", Value::i64(std::numeric_limits<std::int64_t>::min())));
  CHECK(parses_to("9223372036854775808", Value::u64(std::uint64_t(9223372036854775808ULL))));
  CHECK(parses_to("18446744073709551615", Value::u64(std::numeric_limits<std::uint64_t>::max())));
  CHECK(parses_to("1.0", Value::f64(1.0)));
  CHECK(parses_to("1e2", Value::f64(100.0)));
  CHECK(parses_to("-2.5e-3", Value::f64(-0.0025)));
  CHECK(parses_to("3.141592653589793", Value::f64(3.141592653589793)));

  // Strings: escapes, unicode escapes, surrogate pairs
  CHECK(parses_to("\"a\\nb\"", Value::string("a\nb")));
  CHECK(parses_to("\"\\u0041\"", Value::string("A")));
  CHECK(parses_to("\"\\u00e9\"", Value::string("\xc3\xa9")));
  CHECK(parses_to("\"\\ud83d\\ude00\"", Value::string("\xf0\x9f\x98\x80")));
  CHECK(parses_to("\"\\/\"", Value::string("/")));
  CHECK(parses_to("\"\\u0000\"", Value::string(std::string(1, char(0)))));

  // Arrays and objects preserve order; duplicate key keeps first slot, last value
  CHECK(parses_to("[1,2,3]", Value::array({Value::i64(1), Value::i64(2), Value::i64(3)})));
  CHECK(parses_to("{\"b\":1,\"a\":2}",
                Value::object({{"b", Value::i64(1)}, {"a", Value::i64(2)}})));
  CHECK(parses_to("{\"a\":1,\"b\":9,\"a\":2}",
                Value::object({{"a", Value::i64(2)}, {"b", Value::i64(9)}})));

  // Bytes reserved form
  CHECK(parses_to("{\"$bytes\":\"aGVsbG8=\"}", Value::bytes("hello")));
  CHECK_EQ(renders(Value::bytes("hello")), std::string("{\"$bytes\":\"aGVsbG8=\"}"));
  CHECK(parses_to("{\"$bytes\":\"!!!\"}",
                Value::object({{"$bytes", Value::string("!!!")}})));

  // Canonical serialization is compact and order preserving
  CHECK_EQ(renders(Value::object({{"b", Value::i64(1)}, {"a", Value::array({Value::boolean(true), Value::null()})}})),
           std::string("{\"b\":1,\"a\":[true,null]}"));
  CHECK_EQ(renders(Value::f64(1.0)), std::string("1.0"));
  CHECK_EQ(renders(Value::f64(100.0)), std::string("100.0"));
  CHECK_EQ(renders(Value::string("a\nb\"c")), std::string("\"a\\nb\\\"c\""));

  // Full-variant round trips
  roundtrip(Value::null());
  roundtrip(Value::boolean(true));
  roundtrip(Value::i64(-9223372036854775807LL));
  roundtrip(Value::u64(18446744073709551615ULL));
  // DR-03 calibre normalization: a u64 inside the i64 range parses back as i64
  {
    auto s = serialize_json(Value::u64(5));
    CHECK(s.ok());
    if (s.ok()) CHECK(parses_to(*s.text, Value::i64(5)));
  }
  roundtrip(Value::f64(0.1));
  roundtrip(Value::f64(1e20));
  roundtrip(Value::f64(-2.5e-10));
  roundtrip(Value::string("tab\t and \xc3\xa9 \xf0\x9f\x98\x80"));
  roundtrip(Value::bytes(std::string("\x00\x01\xff", 3)));
  // Collision-free escape: objects resembling the bytes form stay objects
  roundtrip(Value::object({{"$bytes", Value::string("aGVsbG8=")}}));
  roundtrip(Value::object({{"$bytes", Value::string("aGVsbG8=")}, {"$object", Value::i64(1)}}));
  roundtrip(Value::object({{"$bytes", Value::string("aGVsbG8=")}, {"$object", Value::i64(7)}}));
  roundtrip(Value::object({{"$bytes", Value::string("not b64!!")}}));
  roundtrip(Value::object({{"$bytes", Value::i64(1)}}));
  roundtrip(Value::array({Value::i64(1), Value::object({{"k", Value::string("v")}})}));
  roundtrip(Value::object({{"z", Value::array({})}, {"a", Value::object({})}}));

  // R20 (JS converge): non-finite doubles serialize as null, like JSON.stringify
  CHECK_EQ(renders(Value::f64(std::numeric_limits<double>::infinity())), std::string("null"));
  CHECK_EQ(renders(Value::f64(std::numeric_limits<double>::quiet_NaN())), std::string("null"));
  CHECK_EQ(renders(Value::array({Value::f64(std::numeric_limits<double>::infinity())})), std::string("[null]"));
  // R20: lone surrogate escapes are accepted and carried as WTF-8 bytes
  {
    auto r = parse_json("\"\\ud83d\"");
    CHECK(r.ok());
    if (r.ok()) {
      CHECK_EQ(*r.value->as_string(), std::string("\xed\xa0\xbd", 3));
      roundtrip(*r.value);
    }
    auto low = parse_json("\"\\ude00\"");
    CHECK(low.ok());
  }

  // Structured errors: code plus offset, never a crash, never ok
  auto expect_error = [&](std::string_view in, JsonErrorCode code) {
    auto r = parse_json(in);
    CHECK(!r.ok());
    CHECK(r.error.has_value());
    if (r.error) CHECK_EQ(r.error->code, code);
  };
  expect_error("", JsonErrorCode::UnexpectedEnd);
  expect_error("   ", JsonErrorCode::UnexpectedEnd);
  expect_error("tru", JsonErrorCode::UnexpectedEnd);
  expect_error("nulx", JsonErrorCode::UnexpectedCharacter);
  expect_error("01", JsonErrorCode::TrailingInput);
  expect_error("+1", JsonErrorCode::UnexpectedCharacter);
  expect_error("-", JsonErrorCode::InvalidNumber);
  expect_error("1.", JsonErrorCode::InvalidNumber);
  expect_error("1e", JsonErrorCode::InvalidNumber);
  // R20 (JS converge): overflow magnitudes become f64 instead of errors
  CHECK(parses_to("1e999", Value::f64(std::numeric_limits<double>::infinity())));
  CHECK(parses_to("1e-9999", Value::f64(0.0)));
  CHECK(parses_to("18446744073709551616", Value::f64(18446744073709551616.0)));
  CHECK(parses_to("-9223372036854775809", Value::f64(-9223372036854775808.0)));
  expect_error("\"unterminated", JsonErrorCode::UnexpectedEnd);
  expect_error("\"bad\\xescape\"", JsonErrorCode::InvalidEscape);
  expect_error("\"\\u00zz\"", JsonErrorCode::InvalidUnicodeEscape);
  expect_error(std::string("\"a") + char(1) + "b\"", JsonErrorCode::ControlCharacterInString);
  expect_error(std::string("\"") + char(0xFF) + "\"", JsonErrorCode::InvalidUtf8);
  expect_error("[1,]", JsonErrorCode::UnexpectedCharacter);
  expect_error("[1 2]", JsonErrorCode::UnexpectedCharacter);
  expect_error("{\"a\" 1}", JsonErrorCode::UnexpectedCharacter);
  expect_error("{a:1}", JsonErrorCode::UnexpectedCharacter);
  expect_error("{\"a\":1,}", JsonErrorCode::UnexpectedCharacter);
  expect_error("{} extra", JsonErrorCode::TrailingInput);
  expect_error("[]]", JsonErrorCode::TrailingInput);

  // Error position tracks line and column
  {
    auto r = parse_json("[1,\n  x]");
    CHECK(!r.ok());
    if (r.error) {
      CHECK_EQ(r.error->line, std::size_t(2));
      CHECK_EQ(r.error->offset, std::size_t(6));
    }
  }

  // Depth guard
  {
    std::string deep(600, 91);  // '[' x600
    auto r = parse_json(deep);
    CHECK(!r.ok());
    if (r.error) CHECK_EQ(r.error->code, JsonErrorCode::DepthExceeded);
  }

  // R21: duplicate keys smuggled past the factory (raw mutation) fail serialization
  {
    auto dup = Value::object({{"a", Value::i64(1)}});
    dup.as_object_mut()->push_back({"a", Value::i64(2)});
    auto r = serialize_json(dup);
    CHECK(!r.ok());
    if (r.error) CHECK_EQ(r.error->code, JsonErrorCode::UnserializableValue);
  }

  // Invalid UTF-8 inside a serialized string is a structured error
  {
    auto r = serialize_json(Value::string(std::string(1, char(0xFF))));
    CHECK(!r.ok());
    if (r.error) CHECK_EQ(r.error->code, JsonErrorCode::InvalidUtf8);
  }

  // Whitespace around the top-level value is accepted
  CHECK(parses_to(" \t\r\n [ true ] \n", Value::array({Value::boolean(true)})));

  return zrtest::finish();
}

