// libFuzzer harness (optional, Clang only; guarded by ZETA_RUNTIME_FUZZ).
// Deterministic seed-corpus round-trip coverage lives in
// tests/fuzz_roundtrip_test.cpp and needs no fuzzer runtime.
#include <cstddef>
#include <cstdint>
#include <string>

#include "zeta/runtime/json.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string input(reinterpret_cast<const char*>(data), size);
  auto parsed = zeta::runtime::parse_json(input);
  if (!parsed.ok()) return 0;
  auto rendered = zeta::runtime::serialize_json(*parsed.value);
  if (!rendered.ok()) return 1;
  auto reparsed = zeta::runtime::parse_json(*rendered.text);
  if (!reparsed.ok()) return 1;
  return (*reparsed.value == *parsed.value) ? 0 : 1;
}

