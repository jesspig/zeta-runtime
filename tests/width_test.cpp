#include <string>

#include "test_framework.hpp"
#include "zeta/runtime/unicode_width.hpp"

using namespace zeta::runtime;

int main() {
  // ASCII is width 1 per codepoint
  CHECK_EQ(codepoint_width(U'a'), 1);
  CHECK_EQ(codepoint_width(U' '), 1);
  CHECK_EQ(string_width("hello").columns, std::size_t(5));
  CHECK_EQ(string_width("").columns, std::size_t(0));

  // Controls are zero width
  CHECK_EQ(codepoint_width(char32_t(0)), 0);
  CHECK_EQ(codepoint_width(char32_t(0x1F)), 0);
  CHECK_EQ(codepoint_width(char32_t(0x7F)), 0);
  CHECK_EQ(codepoint_width(char32_t(0x85)), 0);
  CHECK_EQ(string_width("a\tb").columns, std::size_t(2));

  // Combining marks are zero width (U+0301 acute, U+20D0)
  CHECK_EQ(codepoint_width(char32_t(0x0301)), 0);
  CHECK_EQ(codepoint_width(char32_t(0x20D0)), 0);
  CHECK_EQ(string_width("e\xcc\x81").columns, std::size_t(1));  // e + combining acute

  // Zero width space and variation selector
  CHECK_EQ(codepoint_width(char32_t(0x200B)), 0);
  CHECK_EQ(codepoint_width(char32_t(0xFE0F)), 0);

  // Wide: CJK, Hiragana, Hangul syllables, fullwidth forms
  CHECK_EQ(codepoint_width(char32_t(0x4E2D)), 2);  // CJK
  CHECK_EQ(codepoint_width(char32_t(0x3042)), 2);  // Hiragana a
  CHECK_EQ(codepoint_width(char32_t(0x30A2)), 2);  // Katakana a
  CHECK_EQ(codepoint_width(char32_t(0xAC00)), 2);  // Hangul syllable
  CHECK_EQ(codepoint_width(char32_t(0xFF21)), 2);  // fullwidth A
  CHECK_EQ(codepoint_width(char32_t(0x1100)), 2);  // Hangul Jamo

  // Emoji plane codepoints are wide
  CHECK_EQ(codepoint_width(char32_t(0x1F600)), 2);
  CHECK_EQ(string_width("\xf0\x9f\x98\x80").columns, std::size_t(2));  // U+1F600

  // Accented latin letters are width 1
  CHECK_EQ(codepoint_width(char32_t(0x00E9)), 1);
  CHECK_EQ(string_width("\xc3\xa9").columns, std::size_t(1));

  // Mixed string: a + CJK + combining sequence
  CHECK_EQ(string_width("a\xe4\xb8\xad\xcc\x81").columns, std::size_t(3));

  // Invalid bytes: counted one column each and tallied
  {
    auto r = string_width(std::string(1, char(0xFF)));
    CHECK_EQ(r.columns, std::size_t(1));
    CHECK_EQ(r.invalid_bytes, std::size_t(1));
  }
  {
    auto r = string_width(std::string("a") + char(0xC3) + "b");
    CHECK(r.invalid_bytes >= 1);
    CHECK(r.columns >= 2);
  }
  {
    auto r = string_width("plain");
    CHECK_EQ(r.invalid_bytes, std::size_t(0));
  }

  // Lone-surrogate WTF-8 bytes count as one column with no invalid bytes (R20)
  CHECK_EQ(string_width("\xed\xa0\xbd").columns, std::size_t(1));
  CHECK_EQ(string_width("\xed\xa0\xbd").invalid_bytes, std::size_t(0));

  // Boundary codepoints around wide ranges
  CHECK_EQ(codepoint_width(char32_t(0x9FFF)), 2);
  CHECK_EQ(codepoint_width(char32_t(0x3040)), 1);
  CHECK_EQ(codepoint_width(char32_t(0xAC00 - 1)), 1);
  CHECK_EQ(codepoint_width(char32_t(0xFF60)), 2);
  CHECK_EQ(codepoint_width(char32_t(0xFF61)), 1);  // halfwidth katakana single width

  return zrtest::finish();
}

