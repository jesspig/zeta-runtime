#pragma once

// Self-written Unicode terminal-width table (IF-04 width query).
// EXTENSION API (R22): no counterpart in the TS cordis/events surface;
// C++-side addition for terminal consumers.
// codepoint_width returns 0 for control and combining characters,
// 2 for wide and fullwidth codepoints, and 1 otherwise. string_width
// decodes UTF-8 and counts each invalid byte as one column while
// tallying it in invalid_bytes.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace zeta::runtime {

struct WidthResult {
  std::size_t columns = 0;
  std::size_t invalid_bytes = 0;
};

int codepoint_width(char32_t cp);
WidthResult string_width(std::string_view utf8);

}  // namespace zeta::runtime

