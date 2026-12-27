// Small JSON reader and writer for the messages exchanged with the Rust core and the phone.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace json {

class Value {
 public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  Value() = default;
  static Value parse(std::string_view text, bool* ok = nullptr);

  Type type() const { return type_; }
  bool isNull() const { return type_ == Type::Null; }
  bool isNumber() const { return type_ == Type::Number; }
  bool isString() const { return type_ == Type::String; }
  bool isArray() const { return type_ == Type::Array; }
  bool isObject() const { return type_ == Type::Object; }

  double num(double fallback = 0) const { return type_ == Type::Number ? num_ : fallback; }
  int64_t i64(int64_t fallback = 0) const;
  int i(int fallback = 0) const { return static_cast<int>(i64(fallback)); }
  bool b(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }
  const std::string& str() const;  // empty unless a string
  std::wstring wstr() const;

  bool has(std::string_view key) const;
  const Value& operator[](std::string_view key) const;  // null value when missing
  const Value& operator[](size_t index) const;
  size_t size() const { return type_ == Type::Array ? items_.size() : members_.size(); }
  std::string dump() const;  // back to JSON text
  const std::vector<Value>& items() const { return items_; }
  const std::vector<std::pair<std::string, Value>>& members() const { return members_; }

 private:
  friend class Parser;
  Type type_ = Type::Null;
  bool bool_ = false;
  double num_ = 0;
  bool isInt_ = false;
  int64_t int_ = 0;
  std::string str_;
  std::vector<Value> items_;
  std::vector<std::pair<std::string, Value>> members_;
};

// JSON string literal (with quotes) for UTF-8 text.
std::string quote(std::string_view utf8);
std::string quote(std::wstring_view text);

// JSON text of a number or a boolean (values for Model::set).
std::string number(double v);
std::string number(int64_t v);
inline std::string number(int v) { return number(static_cast<int64_t>(v)); }
inline std::string boolean(bool v) { return v ? "true" : "false"; }

// Replace only after the entire new state has reached disk. Leaves a previous good copy in .bak.
bool saveState(const std::wstring& path, std::string_view text);
Value loadState(const std::wstring& path, std::string_view arrayKey, bool& recovered);

// Builds an object: Object().add("type", "set").raw("settings", inner).str()
class Object {
 public:
  Object& add(std::string_view key, std::string_view value);
  Object& add(std::string_view key, const char* value) { return add(key, std::string_view(value)); }
  Object& add(std::string_view key, double value);
  Object& add(std::string_view key, int value) { return add(key, static_cast<int64_t>(value)); }
  Object& add(std::string_view key, int64_t value);
  Object& add(std::string_view key, bool value);
  Object& raw(std::string_view key, std::string_view json);  // value already encoded
  std::string str() const { return text_ + "}"; }
  bool empty() const { return text_.size() <= 1; }

 private:
  void key(std::string_view k);
  std::string text_ = "{";
};

}  // namespace json
