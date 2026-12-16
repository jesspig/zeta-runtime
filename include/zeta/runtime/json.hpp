#pragma once

// Self-written JSON parser and serializer (IF-01). Failures return a
// structured error carrying a byte offset, line and column; no exception
// crosses this interface.
//
// Translation-audit notes (R19/R20):
// - The $bytes/$object forms are a C++-side representation extension for
//   the Bytes variant (JS has no bytes value; a parsed {"$bytes": ...}
//   object there stays a plain object). Genuine objects of that shape
//   are escaped on output with a counting $object marker.
// - JS number/stringify edges converge: overflow magnitudes parse to
//   f64 (+/-Infinity or rounded double), non-finite doubles serialize
//   as null, lone-surrogate escapes are accepted as WTF-8 payloads and
//   re-emitted as escapes. NumberOutOfRange/LoneSurrogate codes remain
//   in the enum for compatibility but are no longer produced.
// - Registered deviation: nesting is capped (256) for stack safety;
//   JS imposes no fixed cap.
// - Integers use the DR-03 calibre (see value.hpp): a serialized u64
//   inside the i64 range parses back as i64; numeric equality compares
//   by normalized value.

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

