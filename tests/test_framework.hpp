#pragma once
// Minimal non-throwing test harness: standard library only.
#include <iostream>
#include <string>

namespace zrtest {
inline int& checks() { static int n = 0; return n; }
inline int& failures() { static int n = 0; return n; }
inline int finish() {
  std::cout << "checks=" << checks() << " failures=" << failures() << "\n";
  return failures() == 0 ? 0 : 1;
}
}  // namespace zrtest

#define CHECK(cond)                                                            \
  do {                                                                         \
    ++zrtest::checks();                                                        \
    if (!(cond)) {                                                             \
      ++zrtest::failures();                                                    \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << " CHECK("      \
                << #cond << ")\n";                                           \
    }                                                                          \
  } while (0)

#define CHECK_EQ(a, b)                                                         \
  do {                                                                         \
    ++zrtest::checks();                                                        \
    if (!((a) == (b))) {                                                       \
      ++zrtest::failures();                                                    \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << " CHECK_EQ("    \
                << #a << ", " << #b << ")\n";                               \
    }                                                                          \
  } while (0)

#define CHECK_MSG(cond, msg)                                                   \
  do {                                                                         \
    ++zrtest::checks();                                                        \
    if (!(cond)) {                                                             \
      ++zrtest::failures();                                                    \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << " " << msg     \
                << " (" #cond ")\n";                                        \
    }                                                                          \
  } while (0)

