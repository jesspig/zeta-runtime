#pragma once

// zeta-runtime unified value model (IF-01). Original implementation,
// standard library only. Numeric calibre is defined here once (DR-03):
// integers are signed 64-bit when they fit, unsigned 64-bit otherwise,
// and non-integer JSON numbers are double. Accessors are strict:
// they never convert between variants.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace zeta::runtime {

enum class ValueType { Null, Bool, I64, U64, F64, String, Bytes, Array, Object };

class Value {
 public:
  using Array = std::vector<Value>;
  using Object = std::vector<std::pair<std::string, Value>>;
  using Bytes = std::vector<std::uint8_t>;

  Value() = default;  // Null

  static Value null() { return Value{}; }
  static Value boolean(bool v) { Value r; r.data_ = v; return r; }
  static Value i64(std::int64_t v) { Value r; r.data_ = v; return r; }
  static Value u64(std::uint64_t v) { Value r; r.data_ = v; return r; }
  static Value f64(double v) { Value r; r.data_ = v; return r; }
  static Value string(std::string v) { Value r; r.data_ = std::move(v); return r; }
  static Value bytes(Bytes v) { Value r; r.data_ = std::move(v); return r; }
  static Value bytes(std::string_view v) {
    return bytes(Bytes(v.begin(), v.end()));
  }
  static Value array(Array v) { Value r; r.data_ = std::move(v); return r; }
  static Value object(Object v) { Value r; r.data_ = std::move(v); return r; }

  ValueType type() const {
    switch (data_.index()) {
      case 0: return ValueType::Null;
      case 1: return ValueType::Bool;
      case 2: return ValueType::I64;
      case 3: return ValueType::U64;
      case 4: return ValueType::F64;
      case 5: return ValueType::String;
      case 6: return ValueType::Bytes;
      case 7: return ValueType::Array;
      default: return ValueType::Object;
    }
  }

  bool is_null() const { return type() == ValueType::Null; }
  bool is_bool() const { return type() == ValueType::Bool; }
  bool is_i64() const { return type() == ValueType::I64; }
  bool is_u64() const { return type() == ValueType::U64; }
  bool is_f64() const { return type() == ValueType::F64; }
  bool is_number() const {
    const auto t = type();
    return t == ValueType::I64 || t == ValueType::U64 || t == ValueType::F64;
  }
  bool is_string() const { return type() == ValueType::String; }
  bool is_bytes() const { return type() == ValueType::Bytes; }
  bool is_array() const { return type() == ValueType::Array; }
  bool is_object() const { return type() == ValueType::Object; }

  std::optional<bool> as_bool() const {
    if (const auto* p = std::get_if<bool>(&data_)) return *p;
    return std::nullopt;
  }
  std::optional<std::int64_t> as_i64() const {
    if (const auto* p = std::get_if<std::int64_t>(&data_)) return *p;
    return std::nullopt;
  }
  std::optional<std::uint64_t> as_u64() const {
    if (const auto* p = std::get_if<std::uint64_t>(&data_)) return *p;
    return std::nullopt;
  }
  std::optional<double> as_f64() const {
    if (const auto* p = std::get_if<double>(&data_)) return *p;
    return std::nullopt;
  }
  const std::string* as_string() const { return std::get_if<std::string>(&data_); }
  const Bytes* as_bytes() const { return std::get_if<Bytes>(&data_); }
  const Array* as_array() const { return std::get_if<Array>(&data_); }
  const Object* as_object() const { return std::get_if<Object>(&data_); }
  Array* as_array_mut() { return std::get_if<Array>(&data_); }
  Object* as_object_mut() { return std::get_if<Object>(&data_); }

  const Value* find(std::string_view key) const {
    const auto* obj = as_object();
    if (!obj) return nullptr;
    for (const auto& kv : *obj) {
      if (kv.first == key) return &kv.second;
    }
    return nullptr;
  }

  // Object mutation: replaces the value in place (keeping the original
  // position) when the key exists, otherwise appends. Returns false when
  // this value is not an object.
  bool set(std::string key, Value v) {
    auto* obj = as_object_mut();
    if (!obj) return false;
    for (auto& kv : *obj) {
      if (kv.first == key) { kv.second = std::move(v); return true; }
    }
    obj->emplace_back(std::move(key), std::move(v));
    return true;
  }
  bool erase(std::string_view key) {
    auto* obj = as_object_mut();
    if (!obj) return false;
    for (auto it = obj->begin(); it != obj->end(); ++it) {
      if (it->first == key) { obj->erase(it); return true; }
    }
    return false;
  }

  std::size_t size() const {
    switch (type()) {
      case ValueType::String: return as_string()->size();
      case ValueType::Bytes: return as_bytes()->size();
      case ValueType::Array: return as_array()->size();
      case ValueType::Object: return as_object()->size();
      default: return 0;
    }
  }

  bool operator==(const Value& other) const { return data_ == other.data_; }
  bool operator!=(const Value& other) const { return !(*this == other); }

 private:
  std::variant<std::monostate, bool, std::int64_t, std::uint64_t, double,
               std::string, Bytes, Array, Object>
      data_{};
};

inline const char* value_type_name(ValueType t) {
  switch (t) {
    case ValueType::Null: return "null";
    case ValueType::Bool: return "bool";
    case ValueType::I64: return "i64";
    case ValueType::U64: return "u64";
    case ValueType::F64: return "f64";
    case ValueType::String: return "string";
    case ValueType::Bytes: return "bytes";
    case ValueType::Array: return "array";
    case ValueType::Object: return "object";
  }
  return "unknown";
}

}  // namespace zeta::runtime

