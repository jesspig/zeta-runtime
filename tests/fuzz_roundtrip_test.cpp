#include <string>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/json.hpp"

using namespace zeta::runtime;

namespace {
struct Rng {
  std::uint64_t s;
  std::uint64_t next() {
    s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s;
  }
  std::size_t below(std::size_t n) { return n == 0 ? 0 : std::size_t(next() % n); }
};

Value random_value(Rng& rng, int depth) {
  static const char* kStrings[] = {"", "a", "hello", "tab\there",
                                   "\xc3\xa9", "\xf0\x9f\x98\x80", "quote\"x", "aGVsbG8="};
  static const char* kKeys[] = {"a", "bb", "key", "\xc3\xa9key", "$bytes", "$object"};
  const std::size_t kinds = depth <= 0 ? 6 : 9;
  switch (rng.below(kinds)) {
    case 0: return Value::null();
    case 1: return Value::boolean(rng.below(2) != 0);
    case 2: return Value::i64(static_cast<std::int64_t>(rng.next() % 2000000) - 1000000);
    case 3: {  // u64 above the i64 ceiling: in-range u64 normalizes to i64 on parse (DR-03)
      const std::uint64_t base = std::uint64_t(9223372036854775807ULL) + 1;
      return Value::u64(base + (rng.next() % (std::uint64_t(18446744073709551615ULL) - base + 1)));
    }
    case 4: return Value::f64(static_cast<double>(rng.below(100000)) / 1000.0 - 50.0);
    case 5: return Value::string(kStrings[rng.below(8)]);
    case 6: {
      std::string raw;
      const std::size_t n = rng.below(6);
      for (std::size_t i = 0; i < n; ++i) raw.push_back(char(rng.below(256)));
      return Value::bytes(raw);
    }
    case 7: {
      Value::Array items;
      const std::size_t n = rng.below(4);
      for (std::size_t i = 0; i < n; ++i) items.push_back(random_value(rng, depth - 1));
      return Value::array(std::move(items));
    }
    default: {
      Value::Object entries;
      const std::size_t n = rng.below(4);
      for (std::size_t i = 0; i < n; ++i) {
        std::string key = kKeys[rng.below(6)];
        bool duplicate = false;
        for (const auto& kv : entries) { if (kv.first == key) duplicate = true; }
        if (!duplicate) entries.emplace_back(key, random_value(rng, depth - 1));
      }
      return Value::object(std::move(entries));
    }
  }
}

void check_reparse_equal(const Value& v) {
  auto s = serialize_json(v);
  CHECK(s.ok());
  if (!s.ok()) return;
  auto p = parse_json(*s.text);
  CHECK(p.ok());
  if (p.ok() && *p.value != v) {
    auto again = serialize_json(*p.value);
    std::cerr << "MISMATCH original=" << *s.text << " reparsed="
              << (again.ok() ? *again.text : std::string("<err>")) << "\n";
  }
  if (p.ok()) CHECK_EQ(*p.value, v);
}
}  // namespace

int main() {
  // Deterministic seeded value round trips across all variants.
  Rng rng{0x9E3779B97F4A7C15ULL};
  for (int i = 0; i < 4000; ++i) {
    check_reparse_equal(random_value(rng, 4));
  }

  // Mutation round trips: any input that parses must serialize and
  // reparse to an equal value. Parser must never crash on mutated bytes.
  const char* seeds[] = {
      "{\"a\":[1,2.5,true,null],\"b\":\"text\"}",
      "[[[\"x\"]],{\"$bytes\":\"AAEC\"}]",
      "\"esc\\n\\u00e9\\ud83d\\ude00\"",
      "-9223372036854775808",
      "18446744073709551615",
      "{\"k\":{\"k2\":[{}]}}",
  };
  Rng mrng{0xD1B54A32D192ED03ULL};
  for (int iter = 0; iter < 20000; ++iter) {
    std::string mutated = seeds[mrng.below(6)];
    const std::size_t edits = 1 + mrng.below(3);
    for (std::size_t e = 0; e < edits && !mutated.empty(); ++e) {
      const std::size_t pos = mrng.below(mutated.size());
      switch (mrng.below(3)) {
        case 0: mutated[pos] = char(mrng.below(256)); break;
        case 1: mutated.erase(mutated.begin() + static_cast<std::ptrdiff_t>(pos)); break;
        default: mutated.insert(mutated.begin() + static_cast<std::ptrdiff_t>(pos), char(mrng.below(256))); break;
      }
    }
    auto parsed = parse_json(mutated);
    if (!parsed.ok()) continue;
    auto rendered = serialize_json(*parsed.value);
    CHECK(rendered.ok());
    if (!rendered.ok()) continue;
    auto reparsed = parse_json(*rendered.text);
    CHECK(reparsed.ok());
    if (!reparsed.ok()) continue;
    // R20 converge: non-finite numbers serialize to null (JS lossy), so the
    // invariant is idempotence after one round trip, not strict equality.
    auto rendered2 = serialize_json(*reparsed.value);
    CHECK(rendered2.ok());
    if (rendered2.ok()) CHECK_EQ(*rendered2.text, *rendered.text);
  }

  return zrtest::finish();
}

