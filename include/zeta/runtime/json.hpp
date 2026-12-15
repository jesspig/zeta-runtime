#pragma once

// Self-written JSON parser and serializer (IF-01). Failures return a
// structured error carrying a byte offset, line and column; no exception
// crosses this interface. Bytes values use the reserved single-key
// object form {"$bytes": "<base64>"}. A genuine object of that shape is
// escaped on output with a counting $object marker, so every Value
// round-trips variant-exactly. Integers
// use the DR-03 calibre: a serialized u64 inside the i64 range parses
// back as i64, because JSON text carries no variant tag for integers.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "zeta/runtime/value.hpp"

namespace zeta::runtime {

enum class JsonErrorCode {
  None = 0,
  UnexpectedEnd,
  UnexpectedCharacter,
  InvalidNumber,
  NumberOutOfRange,
  InvalidString,
  InvalidEscape,
  InvalidUnicodeEscape,
  LoneSurrogate,
  ControlCharacterInString,
  InvalidUtf8,
  TrailingInput,
  DepthExceeded,
  UnserializableValue,
};

struct JsonError {
  JsonErrorCode code = JsonErrorCode::None;
  std::size_t offset = 0;  // byte offset into the input (or string payload)
  std::size_t line = 1;    // 1-based
  std::size_t column = 1;  // 1-based, in bytes since the last newline
  std::string message;
  bool ok() const { return code == JsonErrorCode::None; }
};

struct ParseResult {
  std::optional<Value> value;
  std::optional<JsonError> error;
  bool ok() const { return value.has_value() && !error.has_value(); }
};

struct SerializeResult {
  std::optional<std::string> text;
  std::optional<JsonError> error;
  bool ok() const { return text.has_value() && !error.has_value(); }
};

const char* json_error_code_name(JsonErrorCode code);

ParseResult parse_json(std::string_view input);
SerializeResult serialize_json(const Value& value);

}  // namespace zeta::runtime

