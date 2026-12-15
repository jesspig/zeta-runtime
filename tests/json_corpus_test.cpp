#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "test_framework.hpp"
#include "zeta/runtime/json.hpp"

using namespace zeta::runtime;
namespace fs = std::filesystem;

namespace {
std::string slurp(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
std::string trimmed(std::string s) {
  while (!s.empty() && (s.back() == char(10) || s.back() == char(13) || s.back() == char(32))) s.pop_back();
  return s;
}
}  // namespace

int main() {
#ifndef ZETA_RUNTIME_TEST_CORPUS_DIR
  std::cerr << "corpus dir macro missing\n";
  return 1;
#else
  const fs::path dir = ZETA_RUNTIME_TEST_CORPUS_DIR;
  std::vector<fs::path> inputs;
  for (const auto& e : fs::directory_iterator(dir)) {
    const std::string name = e.path().filename().string();
    const std::string suffix = ".input.json";
    if (name.size() >= suffix.size() &&
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
      inputs.push_back(e.path());
    }
  }
  std::sort(inputs.begin(), inputs.end());
  CHECK(!inputs.empty());
  for (const auto& input_path : inputs) {
    std::string stem = input_path.filename().string();
    stem.resize(stem.size() - std::string(".input.json").size());
    const fs::path expected_path = dir / (stem + ".expected.json");
    CHECK(fs::exists(expected_path));
    const std::string expected = trimmed(slurp(expected_path));
    auto parsed = parse_json(slurp(input_path));
    CHECK_MSG(parsed.ok(), stem);
    if (!parsed.ok()) continue;
    auto rendered = serialize_json(*parsed.value);
    CHECK_MSG(rendered.ok(), stem);
    if (!rendered.ok()) continue;
    CHECK_MSG(*rendered.text == expected, stem + " got=" + *rendered.text);
    auto reparsed = parse_json(expected);
    CHECK(reparsed.ok());
    if (reparsed.ok()) CHECK_EQ(*reparsed.value, *parsed.value);
  }
  return zrtest::finish();
#endif
}

