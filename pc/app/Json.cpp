#include "app/Json.h"

#include <windows.h>

#include "ui/Base.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace json {

namespace {

const Value& nullValue() {
  static const Value v;
  return v;
}

void appendUtf8(std::string& out, uint32_t cp) {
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

}  // namespace

class Parser {
 public:
  explicit Parser(std::string_view s) : s_(s) {}

  bool parse(Value& out) {
    if (!value(out, 0)) return false;
    skip();
    return i_ == s_.size();
  }

 private:
  void skip() {
    while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\n' || s_[i_] == '\r' || s_[i_] == '\t')) ++i_;
  }

  bool literal(std::string_view word) {
    if (s_.substr(i_, word.size()) != word) return false;
    i_ += word.size();
    return true;
  }

  bool value(Value& v, int depth) {
    if (depth > 64) return false;
    skip();
    if (i_ >= s_.size()) return false;
    char c = s_[i_];
    if (c == '{') return object(v, depth);
    if (c == '[') return array(v, depth);
    if (c == '"') {
      v.type_ = Value::Type::String;
      return string(v.str_);
    }
    if (c == 't' && literal("true")) {
      v.type_ = Value::Type::Bool;
      v.bool_ = true;
      return true;
    }
    if (c == 'f' && literal("false")) {
      v.type_ = Value::Type::Bool;
      v.bool_ = false;
      return true;
    }
    if (c == 'n' && literal("null")) {
      v.type_ = Value::Type::Null;
      return true;
    }
    return number(v);
  }

  bool number(Value& v) {
    size_t start = i_;
    if (i_ < s_.size() && s_[i_] == '-') ++i_;
    bool isInt = true;
    while (i_ < s_.size()) {
      char c = s_[i_];
      if (c >= '0' && c <= '9') {
        ++i_;
      } else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
        isInt = false;
        ++i_;
      } else {
        break;
      }
    }
    if (i_ == start) return false;
    std::string_view text = s_.substr(start, i_ - start);
    v.type_ = Value::Type::Number;
    double d = 0;
    auto r = std::from_chars(text.data(), text.data() + text.size(), d);
    if (r.ec != std::errc()) return false;
    v.num_ = d;
    if (isInt) {
      int64_t n = 0;
      auto ri = std::from_chars(text.data(), text.data() + text.size(), n);
      v.isInt_ = ri.ec == std::errc();
      v.int_ = n;
    }
    return true;
  }

  bool hex4(uint32_t& out) {
    if (i_ + 4 > s_.size()) return false;
    out = 0;
    for (int k = 0; k < 4; ++k) {
      char c = s_[i_++];
      out <<= 4;
      if (c >= '0' && c <= '9') {
        out |= static_cast<uint32_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        out |= static_cast<uint32_t>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        out |= static_cast<uint32_t>(c - 'A' + 10);
      } else {
        return false;
      }
    }
    return true;
  }

  bool string(std::string& out) {
    ++i_;  // opening quote
    while (i_ < s_.size()) {
      char c = s_[i_++];
      if (c == '"') return true;
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (i_ >= s_.size()) return false;
      char e = s_[i_++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          uint32_t cp = 0;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00 && i_ + 6 <= s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
            i_ += 2;
            uint32_t lo = 0;
            if (!hex4(lo)) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          appendUtf8(out, cp);
          break;
        }
        default: return false;
      }
    }
    return false;
  }

  bool array(Value& v, int depth) {
    v.type_ = Value::Type::Array;
    ++i_;
    skip();
    if (i_ < s_.size() && s_[i_] == ']') {
      ++i_;
      return true;
    }
    for (;;) {
      Value item;
      if (!value(item, depth + 1)) return false;
      v.items_.push_back(std::move(item));
      skip();
      if (i_ >= s_.size()) return false;
      if (s_[i_] == ',') {
        ++i_;
        continue;
      }
      if (s_[i_] == ']') {
        ++i_;
        return true;
      }
      return false;
    }
  }

  bool object(Value& v, int depth) {
    v.type_ = Value::Type::Object;
    ++i_;
    skip();
    if (i_ < s_.size() && s_[i_] == '}') {
      ++i_;
      return true;
    }
    for (;;) {
      skip();
      if (i_ >= s_.size() || s_[i_] != '"') return false;
      std::string key;
      if (!string(key)) return false;
      skip();
      if (i_ >= s_.size() || s_[i_] != ':') return false;
      ++i_;
      Value item;
      if (!value(item, depth + 1)) return false;
      v.members_.emplace_back(std::move(key), std::move(item));
      skip();
      if (i_ >= s_.size()) return false;
      if (s_[i_] == ',') {
        ++i_;
        continue;
      }
      if (s_[i_] == '}') {
        ++i_;
        return true;
      }
      return false;
    }
  }

  std::string_view s_;
  size_t i_ = 0;
};

Value Value::parse(std::string_view text, bool* ok) {
  Value v;
  bool good = Parser(text).parse(v);
  if (ok) *ok = good;
  return good ? v : Value();
}

int64_t Value::i64(int64_t fallback) const {
  if (type_ != Type::Number) return fallback;
  if (isInt_) return int_;
  return static_cast<int64_t>(std::llround(num_));
}

const std::string& Value::str() const {
  static const std::string empty;
  return type_ == Type::String ? str_ : empty;
}

std::wstring Value::wstr() const { return ui::widen(str()); }

bool Value::has(std::string_view key) const {
  for (const auto& m : members_) {
    if (m.first == key) return true;
  }
  return false;
}

const Value& Value::operator[](std::string_view key) const {
  for (const auto& m : members_) {
    if (m.first == key) return m.second;
  }
  return nullValue();
}

const Value& Value::operator[](size_t index) const {
  return index < items_.size() ? items_[index] : nullValue();
}

std::string Value::dump() const {
  switch (type_) {
    case Type::Null: return "null";
    case Type::Bool: return bool_ ? "true" : "false";
    case Type::Number: {
      if (isInt_) return std::to_string(int_);
      char buf[32];
      snprintf(buf, sizeof buf, "%.17g", num_);
      return buf;
    }
    case Type::String: return quote(str_);
    case Type::Array: {
      std::string out = "[";
      for (size_t i = 0; i < items_.size(); ++i) {
        if (i) out.push_back(',');
        out += items_[i].dump();
      }
      return out + "]";
    }
    case Type::Object: {
      std::string out = "{";
      for (size_t i = 0; i < members_.size(); ++i) {
        if (i) out.push_back(',');
        out += quote(members_[i].first) + ":" + members_[i].second.dump();
      }
      return out + "}";
    }
  }
  return "null";
}

std::string quote(std::string_view s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out.push_back('"');
  return out;
}

std::string quote(std::wstring_view text) { return quote(ui::narrow(text)); }

std::string number(double v) {
  char buf[32];
  snprintf(buf, sizeof buf, "%.6g", std::isfinite(v) ? v : 0.0);
  return buf;
}

std::string number(int64_t v) { return std::to_string(v); }

void Object::key(std::string_view k) {
  if (text_.size() > 1) text_.push_back(',');
  text_ += quote(k);
  text_.push_back(':');
}

Object& Object::add(std::string_view k, std::string_view value) {
  key(k);
  text_ += quote(value);
  return *this;
}

Object& Object::add(std::string_view k, double value) {
  key(k);
  char buf[32];
  // A time in a long recording must still land on the same frame after a JSON round trip.
  snprintf(buf, sizeof buf, "%.17g", std::isfinite(value) ? value : 0.0);
  text_ += buf;
  return *this;
}

Object& Object::add(std::string_view k, int64_t value) {
  key(k);
  text_ += std::to_string(value);
  return *this;
}

Object& Object::add(std::string_view k, bool value) {
  key(k);
  text_ += value ? "true" : "false";
  return *this;
}

Object& Object::raw(std::string_view k, std::string_view jsonText) {
  key(k);
  text_ += jsonText;
  return *this;
}

bool saveState(const std::wstring& path, std::string_view text) {
  if (text.size() > MAXDWORD) return false;
  std::wstring tmp = path + L".tmp", bak = path + L".bak";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
            written == text.size() && FlushFileBuffers(f);
  CloseHandle(f);
  if (ok) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
      ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
    } else {
      ok = ReplaceFileW(path.c_str(), tmp.c_str(), bak.c_str(), 0, nullptr, nullptr) != 0;
    }
  }
  if (!ok) DeleteFileW(tmp.c_str());
  return ok;
}

Value loadState(const std::wstring& path, std::string_view arrayKey, bool& recovered) {
  recovered = false;
  auto read = [&](const std::wstring& name) {
    HANDLE f = CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return Value{};
    std::string text;
    char buf[65536];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof buf, &got, nullptr) && got > 0) text.append(buf, got);
    CloseHandle(f);
    bool ok = false;
    auto v = Value::parse(text, &ok);
    return ok && v[arrayKey].isArray() ? std::move(v) : Value{};
  };
  auto result = read(path);
  if (result.isObject()) return result;
  bool found = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
  result = read(path + L".bak");
  recovered = found || result.isObject();
  // Preserve a damaged file for manual recovery instead of rotating it over the good backup.
  if (found) MoveFileW(path.c_str(), (path + L".damaged." + std::to_wstring(GetTickCount64())).c_str());
  return result;
}

}  // namespace json
