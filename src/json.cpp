#include "zeta/runtime/json.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <system_error>

namespace zeta::runtime {
namespace {

constexpr std::size_t kMaxDepth = 256;  // bounded recursion for parser and serializer

void line_col(std::string_view input, std::size_t offset, std::size_t& line,
              std::size_t& column) {
  line = 1;
  column = 1;
  const std::size_t n = offset < input.size() ? offset : input.size();
  for (std::size_t i = 0; i < n; ++i) {
    if (input[i] == 10) { ++line; column = 1; }
    else { ++column; }
  }
}

bool decode_utf8_at(std::string_view s, std::size_t pos, char32_t& cp,
                    std::size_t& length) {
  const auto byte_at = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
  const unsigned char b0 = byte_at(pos);
  if (b0 < 0x80) { cp = char32_t(b0); length = 1; return true; }
  std::size_t len = 0;
  char32_t value = 0;
  if ((b0 & 0xE0) == 0xC0) { len = 2; value = char32_t(b0 & 0x1F); }
  else if ((b0 & 0xF0) == 0xE0) { len = 3; value = char32_t(b0 & 0x0F); }
  else if ((b0 & 0xF8) == 0xF0) { len = 4; value = char32_t(b0 & 0x07); }
  else return false;
  if (pos + len > s.size()) return false;
  for (std::size_t i = 1; i < len; ++i) {
    const unsigned char bi = byte_at(pos + i);
    if ((bi & 0xC0) != 0x80) return false;
    value = static_cast<char32_t>((value << 6) | (bi & 0x3F));
  }
  const bool overlong = (len == 2 && value < 0x80) || (len == 3 && value < 0x800) ||
                        (len == 4 && value < 0x10000);
  // Surrogate code points are accepted (WTF-8 payloads, R20): JS strings
  // are UTF-16 and lone surrogates survive a parse/stringify round trip.
  if (overlong || value > 0x10FFFF) return false;
  cp = value;
  length = len;
  return true;
}

void append_utf8(std::string& out, char32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

int base64_value(char c) {
  if (c >= 65 && c <= 90) return c - 65;
  if (c >= 97 && c <= 122) return c - 97 + 26;
  if (c >= 48 && c <= 57) return c - 48 + 52;
  if (c == 43) return 62;
  if (c == 47) return 63;
  return -1;
}

bool decode_base64(std::string_view text, std::vector<std::uint8_t>& out) {
  if (text.size() % 4 != 0) return false;
  std::size_t padding = 0;
  if (!text.empty() && text.back() == 61) ++padding;
  if (text.size() >= 2 && text[text.size() - 2] == 61) ++padding;
  for (std::size_t i = 0; i + padding < text.size(); ++i) {
    if (base64_value(text[i]) < 0) return false;
  }
  out.clear();
  for (std::size_t i = 0; i < text.size(); i += 4) {
    const bool last = (i + 4 >= text.size());
    const std::size_t pad = last ? padding : 0;
    int v[4] = {0, 0, 0, 0};
    for (std::size_t j = 0; j < 4 - pad; ++j) v[j] = base64_value(text[i + j]);
    const std::uint32_t triple = (std::uint32_t(v[0]) << 18) | (std::uint32_t(v[1]) << 12) |
                                 (std::uint32_t(v[2]) << 6) | std::uint32_t(v[3]);
    out.push_back(static_cast<std::uint8_t>((triple >> 16) & 0xFF));
    if (pad < 2) out.push_back(static_cast<std::uint8_t>((triple >> 8) & 0xFF));
    if (pad < 1) out.push_back(static_cast<std::uint8_t>(triple & 0xFF));
  }
  return true;
}

std::string encode_base64(const std::vector<std::uint8_t>& data) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);
  for (std::size_t i = 0; i < data.size(); i += 3) {
    const std::size_t remaining = data.size() - i;
    const std::uint32_t b0 = data[i];
    const std::uint32_t b1 = remaining > 1 ? data[i + 1] : 0;
    const std::uint32_t b2 = remaining > 2 ? data[i + 2] : 0;
    const std::uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(kAlphabet[(triple >> 18) & 63]);
    out.push_back(kAlphabet[(triple >> 12) & 63]);
    out.push_back(remaining > 1 ? kAlphabet[(triple >> 6) & 63] : 61);
    out.push_back(remaining > 2 ? kAlphabet[triple & 63] : 61);
  }
  return out;
}

struct Parser {
  std::string_view input;
  std::size_t pos = 0;
  std::optional<JsonError> error;

  bool fail(JsonErrorCode code, std::size_t offset, const char* message) {
    if (!error) {
      JsonError e;
      e.code = code;
      e.offset = offset;
      line_col(input, offset, e.line, e.column);
      e.message = message;
      error = e;
    }
    return false;
  }
  bool at_end() const { return pos >= input.size(); }
  char peek() const { return at_end() ? char(0) : input[pos]; }
  void skip_ws() {
    while (!at_end()) {
      const char c = input[pos];
      if (c == 32 || c == 9 || c == 10 || c == 13) ++pos;
      else break;
    }
  }

  bool parse_literal(std::string_view word, Value want, Value& out) {
    const std::size_t start = pos;
    if (input.substr(pos, word.size()) == word) {
      pos += word.size();
      out = want;
      return true;
    }
    if (word.size() > input.size() - pos &&
        input.substr(pos) == word.substr(0, input.size() - pos)) {
      return fail(JsonErrorCode::UnexpectedEnd, input.size(), "unexpected end of input");
    }
    return fail(JsonErrorCode::UnexpectedCharacter, start, "invalid literal");
  }

  bool parse_hex4(std::uint32_t& value) {
    value = 0;
    for (int i = 0; i < 4; ++i) {
      if (at_end()) return fail(JsonErrorCode::InvalidUnicodeEscape, pos, "truncated unicode escape");
      const char c = input[pos];
      value <<= 4;
      if (c >= 48 && c <= 57) value |= std::uint32_t(c - 48);
      else if (c >= 97 && c <= 102) value |= std::uint32_t(c - 97 + 10);
      else if (c >= 65 && c <= 70) value |= std::uint32_t(c - 65 + 10);
      else return fail(JsonErrorCode::InvalidUnicodeEscape, pos, "invalid unicode escape");
      ++pos;
    }
    return true;
  }

  bool parse_string_into(std::string& out) {
    // pos is at the opening quote
    ++pos;
    out.clear();
    while (true) {
      if (at_end()) return fail(JsonErrorCode::UnexpectedEnd, pos, "unterminated string");
      const unsigned char c = byte_at_pos();
      if (c == 34) { ++pos; return true; }
      if (c == 92) {
        const std::size_t escape_pos = pos;
        ++pos;
        if (at_end()) return fail(JsonErrorCode::UnexpectedEnd, pos, "unterminated escape");
        const char e = peek();
        ++pos;
        switch (e) {
          case 34: out.push_back(34); break;
          case 92: out.push_back(92); break;
          case 47: out.push_back(47); break;
          case 98: out.push_back(8); break;
          case 102: out.push_back(12); break;
          case 110: out.push_back(10); break;
          case 114: out.push_back(13); break;
          case 116: out.push_back(9); break;
          case 117: {
            std::uint32_t cp = 0;
            if (!parse_hex4(cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              // Proper pair combines; a lone high surrogate is carried as
              // WTF-8 (R20 JS converge) instead of being rejected.
              const bool has_pair = pos + 1 < input.size() && input[pos] == 92 && input[pos + 1] == 117;
              if (has_pair) {
                const std::size_t save = pos;
                pos += 2;
                std::uint32_t low = 0;
                if (parse_hex4(low) && low >= 0xDC00 && low <= 0xDFFF) {
                  cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else {
                  pos = save;
                  if (error) error.reset();
                }
              }
            }
            (void)escape_pos;
            append_utf8(out, cp);
            break;
          }
          default:
            return fail(JsonErrorCode::InvalidEscape, pos - 1, "invalid escape");
        }
        continue;
      }
      if (c < 0x20) {
        return fail(JsonErrorCode::ControlCharacterInString, pos, "control character in string");
      }
      if (c < 0x80) {
        out.push_back(static_cast<char>(c));
        ++pos;
        continue;
      }
      char32_t cp = 0;
      std::size_t length = 0;
      if (!decode_utf8_at(input, pos, cp, length)) {
        return fail(JsonErrorCode::InvalidUtf8, pos, "invalid UTF-8 in string");
      }
      out.append(input.substr(pos, length));
      pos += length;
    }
  }
  unsigned char byte_at_pos() const {
    return static_cast<unsigned char>(input[pos]);
  }

  bool parse_number(Value& out) {
    const std::size_t start = pos;
    bool negative = false;
    if (peek() == 45) { negative = true; ++pos; }
    if (at_end() || peek() < 48 || peek() > 57) {
      return fail(JsonErrorCode::InvalidNumber, pos, "invalid number");
    }
    if (peek() == 48) {
      ++pos;
    } else {
      while (!at_end() && peek() >= 48 && peek() <= 57) ++pos;
    }
    bool is_float = false;
    if (!at_end() && peek() == 46) {
      is_float = true;
      ++pos;
      if (at_end() || peek() < 48 || peek() > 57) {
        return fail(JsonErrorCode::InvalidNumber, pos, "invalid number fraction");
      }
      while (!at_end() && peek() >= 48 && peek() <= 57) ++pos;
    }
    if (!at_end() && (peek() == 101 || peek() == 69)) {
      is_float = true;
      ++pos;
      if (!at_end() && (peek() == 43 || peek() == 45)) ++pos;
      if (at_end() || peek() < 48 || peek() > 57) {
        return fail(JsonErrorCode::InvalidNumber, pos, "invalid number exponent");
      }
      while (!at_end() && peek() >= 48 && peek() <= 57) ++pos;
    }
    const std::string_view text = input.substr(start, pos - start);
    if (is_float) {
      double v = 0;
      const auto res = std::from_chars(text.data(), text.data() + text.size(), v);
      if (res.ec == std::errc::result_out_of_range) {
        // R20 JS converge: overflow becomes +/-Infinity, underflow 0.
        const double fallback = std::strtod(std::string(text).c_str(), nullptr);
        out = Value::f64(fallback);
        return true;
      }
      if (res.ec != std::errc() || res.ptr != text.data() + text.size()) {
        return fail(JsonErrorCode::InvalidNumber, start, "invalid number");
      }
      out = Value::f64(v);
      return true;
    }
    const std::string_view digits = negative ? text.substr(1) : text;
    std::uint64_t magnitude = 0;
    const auto res = std::from_chars(digits.data(), digits.data() + digits.size(), magnitude);
    if (res.ec == std::errc::result_out_of_range) {
      // R20 JS converge: integers beyond u64 round to the nearest double.
      const double fallback = std::strtod(std::string(text).c_str(), nullptr);
      out = Value::f64(fallback);
      return true;
    }
    if (res.ec != std::errc()) return fail(JsonErrorCode::InvalidNumber, start, "invalid number");
    if (negative) {
      constexpr std::uint64_t kMinMagnitude = std::uint64_t(9223372036854775808ULL);
      if (magnitude > kMinMagnitude) {
        const double fallback = std::strtod(std::string(text).c_str(), nullptr);
        out = Value::f64(fallback);
        return true;
      }
      if (magnitude == kMinMagnitude) {
        out = Value::i64(std::numeric_limits<std::int64_t>::min());
      } else {
        out = Value::i64(-static_cast<std::int64_t>(magnitude));
      }
      return true;
    }
    if (magnitude <= std::uint64_t(std::numeric_limits<std::int64_t>::max())) {
      out = Value::i64(static_cast<std::int64_t>(magnitude));
    } else {
      out = Value::u64(magnitude);
    }
    return true;
  }

  bool parse_value(std::size_t depth, Value& out) {
    if (depth > kMaxDepth) {
      return fail(JsonErrorCode::DepthExceeded, pos, "nesting too deep");
    }
    skip_ws();
    if (at_end()) return fail(JsonErrorCode::UnexpectedEnd, pos, "unexpected end of input");
    const char c = peek();
    if (c == 123) return parse_object(depth, out);
    if (c == 91) return parse_array(depth, out);
    if (c == 34) {
      std::string s;
      if (!parse_string_into(s)) return false;
      out = Value::string(std::move(s));
      return true;
    }
    if (c == 116) return parse_literal("true", Value::boolean(true), out);
    if (c == 102) return parse_literal("false", Value::boolean(false), out);
    if (c == 110) return parse_literal("null", Value::null(), out);
    if (c == 45 || (c >= 48 && c <= 57)) return parse_number(out);
    return fail(JsonErrorCode::UnexpectedCharacter, pos, "unexpected character");
  }

  bool parse_array(std::size_t depth, Value& out) {
    ++pos;  // consume open bracket
    Value::Array items;
    skip_ws();
    if (!at_end() && peek() == 93) { ++pos; out = Value::array(std::move(items)); return true; }
    while (true) {
      Value item;
      if (!parse_value(depth + 1, item)) return false;
      items.push_back(std::move(item));
      skip_ws();
      if (at_end()) return fail(JsonErrorCode::UnexpectedEnd, pos, "unexpected end of input");
      if (peek() == 44) { ++pos; continue; }
      if (peek() == 93) { ++pos; break; }
      return fail(JsonErrorCode::UnexpectedCharacter, pos, "expected comma or closing bracket");
    }
    out = Value::array(std::move(items));
    return true;
  }

  bool parse_object(std::size_t depth, Value& out) {
    ++pos;  // consume open brace
    Value::Object entries;
    skip_ws();
    if (!at_end() && peek() == 125) { ++pos; out = Value::object(std::move(entries)); return true; }
    while (true) {
      skip_ws();
      if (at_end()) return fail(JsonErrorCode::UnexpectedEnd, pos, "unexpected end of input");
      if (peek() != 34) {
        return fail(JsonErrorCode::UnexpectedCharacter, pos, "expected object key");
      }
      std::string key;
      if (!parse_string_into(key)) return false;
      skip_ws();
      if (at_end()) return fail(JsonErrorCode::UnexpectedEnd, pos, "unexpected end of input");
      if (peek() != 58) {
        return fail(JsonErrorCode::UnexpectedCharacter, pos, "expected colon after key");
      }
      ++pos;
      Value item;
      if (!parse_value(depth + 1, item)) return false;
      bool replaced = false;
      for (auto& kv : entries) {
        if (kv.first == key) { kv.second = std::move(item); replaced = true; break; }
      }
      if (!replaced) entries.emplace_back(std::move(key), std::move(item));
      skip_ws();
      if (at_end()) return fail(JsonErrorCode::UnexpectedEnd, pos, "unexpected end of input");
      if (peek() == 44) { ++pos; continue; }
      if (peek() == 125) { ++pos; break; }
      return fail(JsonErrorCode::UnexpectedCharacter, pos, "expected comma or closing brace");
    }
    // Reserved bytes form: a lone $bytes key with a canonical base64 string
    // value reads back as Bytes. The two-key escaped form
    // {$bytes: <b64>, $object: n} with n >= 1 reads back as the plain object
    // it escapes (counting down), which keeps genuine objects round-trippable.
    if (!entries.empty() && entries[0].first == "$bytes" &&
        entries[0].second.as_string() != nullptr) {
      std::vector<std::uint8_t> decoded;
      if (decode_base64(*entries[0].second.as_string(), decoded)) {
        if (entries.size() == 1) {
          out = Value::bytes(std::move(decoded));
          return true;
        }
        if (entries.size() == 2 && entries[1].first == "$object" &&
            entries[1].second.as_i64().has_value() && *entries[1].second.as_i64() >= 1) {
          const std::int64_t depth = *entries[1].second.as_i64();
          if (depth == 1) {
            out = Value::object({entries[0]});
          } else {
            out = Value::object({entries[0],
                                 {"$object", Value::i64(depth - 1)}});
          }
          return true;
        }
      }
    }
    out = Value::object(std::move(entries));
    return true;
  }
};

JsonError make_error(JsonErrorCode code, std::size_t offset, const char* message) {
  JsonError e;
  e.code = code;
  e.offset = offset;
  e.line = 1;
  e.column = offset + 1;
  e.message = message;
  return e;
}

bool append_escaped_string(const std::string& s, std::string& out, JsonError& error) {
  std::size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c == 34) { out += "\\\""; ++i; continue; }
    if (c == 92) { out += "\\\\"; ++i; continue; }
    if (c == 8) { out += "\\b"; ++i; continue; }
    if (c == 12) { out += "\\f"; ++i; continue; }
    if (c == 10) { out += "\\n"; ++i; continue; }
    if (c == 13) { out += "\\r"; ++i; continue; }
    if (c == 9) { out += "\\t"; ++i; continue; }
    if (c < 0x20) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "\\u%04x", unsigned(c));
      out += buf;
      ++i;
      continue;
    }
    if (c < 0x80) { out.push_back(static_cast<char>(c)); ++i; continue; }
    char32_t cp = 0;
    std::size_t length = 0;
    if (!decode_utf8_at(s, i, cp, length)) {
      error = make_error(JsonErrorCode::InvalidUtf8, i, "invalid UTF-8 in string");
      return false;
    }
    if (cp >= 0xD800 && cp <= 0xDFFF) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "\\u%04x", unsigned(cp));
      out += buf;
    } else {
      out.append(s, i, length);
    }
    i += length;
  }
  return true;
}

bool append_value(const Value& value, std::string& out, JsonError& error,
                  std::size_t depth) {
  if (depth > kMaxDepth) {
    error = make_error(JsonErrorCode::DepthExceeded, out.size(), "nesting too deep");
    return false;
  }
  switch (value.type()) {
    case ValueType::Null: out += "null"; return true;
    case ValueType::Bool: out += (*value.as_bool() ? "true" : "false"); return true;
    case ValueType::I64: {
      std::array<char, 32> buf{};
      const auto res = std::to_chars(buf.data(), buf.data() + buf.size(), *value.as_i64());
      out.append(buf.data(), res.ptr);
      return true;
    }
    case ValueType::U64: {
      std::array<char, 32> buf{};
      const auto res = std::to_chars(buf.data(), buf.data() + buf.size(), *value.as_u64());
      out.append(buf.data(), res.ptr);
      return true;
    }
    case ValueType::F64: {
      const double d = *value.as_f64();
      if (!std::isfinite(d)) {
        // R20 JS converge: JSON.stringify(NaN/Infinity) is "null".
        out += "null";
        return true;
      }
      std::array<char, 64> buf{};
      const auto res = std::to_chars(buf.data(), buf.data() + buf.size(), d);
      std::string text;
      if (res.ec == std::errc()) {
        text.assign(buf.data(), res.ptr);
      } else {
        char fallback[64];
        std::snprintf(fallback, sizeof(fallback), "%.17g", d);
        text = fallback;
      }
      if (text.find_first_of(".eE") == std::string::npos) text += ".0";
      out += text;
      return true;
    }
    case ValueType::String: {
      out.push_back(34);
      if (!append_escaped_string(*value.as_string(), out, error)) return false;
      out.push_back(34);
      return true;
    }
    case ValueType::Bytes: {
      out += "{\"$bytes\":\"";
      out += encode_base64(*value.as_bytes());
      out += "\"}";
      return true;
    }
    case ValueType::Array: {
      out.push_back(91);
      bool first = true;
      for (const auto& item : *value.as_array()) {
        if (!first) out.push_back(44);
        first = false;
        if (!append_value(item, out, error, depth + 1)) return false;
      }
      out.push_back(93);
      return true;
    }
    case ValueType::Object: {
      // R21: duplicate keys reachable only via raw mutation are rejected;
      // construction and parsing already dedupe like JS objects.
      {
        const auto& entries = *value.as_object();
        for (std::size_t i = 0; i < entries.size(); ++i) {
          for (std::size_t j = i + 1; j < entries.size(); ++j) {
            if (entries[i].first == entries[j].first) {
              error = make_error(JsonErrorCode::UnserializableValue, out.size(),
                                 "duplicate object key");
              return false;
            }
          }
        }
      }
      // Escape objects whose plain form would be read back as Bytes (or as
      // an escaped object) so every Value round-trips variant-exactly.
      {
        const auto& entries = *value.as_object();
        if (!entries.empty() && entries[0].first == "$bytes" &&
            entries[0].second.as_string() != nullptr) {
          std::vector<std::uint8_t> probe;
          if (decode_base64(*entries[0].second.as_string(), probe)) {
            std::int64_t next_depth = 1;
            bool sole = entries.size() == 1;
            bool marked = entries.size() == 2 && entries[1].first == "$object" &&
                          entries[1].second.as_i64().has_value() &&
                          *entries[1].second.as_i64() >= 1;
            if (marked) {
              if (*entries[1].second.as_i64() == std::numeric_limits<std::int64_t>::max()) {
                error = make_error(JsonErrorCode::UnserializableValue, out.size(),
                                   "escape depth overflow");
                return false;
              }
              next_depth = *entries[1].second.as_i64() + 1;
            }
            if (sole || marked) {
              out += "{\"$bytes\":\"";
              if (!append_escaped_string(*entries[0].second.as_string(), out, error)) return false;
              out += "\",\"$object\":";
              std::array<char, 24> num{};
              const auto res = std::to_chars(num.data(), num.data() + num.size(),
                                             next_depth);
              out.append(num.data(), res.ptr);
              out.push_back(125);
              return true;
            }
          }
        }
      }
      out.push_back(123);
      bool first = true;
      for (const auto& kv : *value.as_object()) {
        if (!first) out.push_back(44);
        first = false;
        out.push_back(34);
        if (!append_escaped_string(kv.first, out, error)) return false;
        out.push_back(34);
        out.push_back(58);
        if (!append_value(kv.second, out, error, depth + 1)) return false;
      }
      out.push_back(125);
      return true;
    }
  }
  return true;
}

}  // namespace

const char* json_error_code_name(JsonErrorCode code) {
  switch (code) {
    case JsonErrorCode::None: return "none";
    case JsonErrorCode::UnexpectedEnd: return "unexpected_end";
    case JsonErrorCode::UnexpectedCharacter: return "unexpected_character";
    case JsonErrorCode::InvalidNumber: return "invalid_number";
    case JsonErrorCode::NumberOutOfRange: return "number_out_of_range";
    case JsonErrorCode::InvalidString: return "invalid_string";
    case JsonErrorCode::InvalidEscape: return "invalid_escape";
    case JsonErrorCode::InvalidUnicodeEscape: return "invalid_unicode_escape";
    case JsonErrorCode::LoneSurrogate: return "lone_surrogate";
    case JsonErrorCode::ControlCharacterInString: return "control_character_in_string";
    case JsonErrorCode::InvalidUtf8: return "invalid_utf8";
    case JsonErrorCode::TrailingInput: return "trailing_input";
    case JsonErrorCode::DepthExceeded: return "depth_exceeded";
    case JsonErrorCode::UnserializableValue: return "unserializable_value";
  }
  return "unknown";
}

ParseResult parse_json(std::string_view input) {
  ParseResult result;
  try {
    Parser parser;
    parser.input = input;
    parser.skip_ws();
    if (parser.at_end()) {
      JsonError e;
      e.code = JsonErrorCode::UnexpectedEnd;
      e.offset = input.size();
      e.line = 1;
      e.column = 1;
      e.message = "unexpected end of input";
      result.error = e;
      return result;
    }
    Value value;
    if (!parser.parse_value(0, value)) {
      result.error = parser.error;
      return result;
    }
    parser.skip_ws();
    if (!parser.at_end()) {
      JsonError e;
      e.code = JsonErrorCode::TrailingInput;
      e.offset = parser.pos;
      line_col(input, parser.pos, e.line, e.column);
      e.message = "trailing input after top-level value";
      result.error = e;
      return result;
    }
    result.value = std::move(value);
    return result;
  } catch (...) {
    JsonError e;
    e.code = JsonErrorCode::InvalidString;
    e.offset = 0;
    e.line = 1;
    e.column = 1;
    e.message = "internal parser failure";
    result.error = e;
    return result;
  }
}

SerializeResult serialize_json(const Value& value) {
  SerializeResult result;
  try {
    std::string out;
    JsonError error;
    if (!append_value(value, out, error, 0)) {
      result.error = error;
      return result;
    }
    result.text = std::move(out);
    return result;
  } catch (...) {
    JsonError e;
    e.code = JsonErrorCode::UnserializableValue;
    e.offset = 0;
    e.line = 1;
    e.column = 1;
    e.message = "internal serializer failure";
    result.error = e;
    return result;
  }
}

}  // namespace zeta::runtime

