// Basic geometry, colors and small helpers shared by the UI library and the app.
// All coordinates are device-independent pixels (DIP, 1/96 inch) in window space.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace ui {

struct Point {
  float x = 0, y = 0;
};

struct Size {
  float w = 0, h = 0;
};

struct Insets {
  float l = 0, t = 0, r = 0, b = 0;
  static constexpr Insets all(float v) { return {v, v, v, v}; }
  static constexpr Insets xy(float x, float y) { return {x, y, x, y}; }
};

struct Rect {
  float x = 0, y = 0, w = 0, h = 0;

  constexpr float r() const { return x + w; }
  constexpr float b() const { return y + h; }
  constexpr float cx() const { return x + w * 0.5f; }
  constexpr float cy() const { return y + h * 0.5f; }
  constexpr bool empty() const { return w <= 0 || h <= 0; }
  constexpr bool contains(Point p) const { return p.x >= x && p.y >= y && p.x < x + w && p.y < y + h; }
  Rect inset(float d) const { return inset(Insets::all(d)); }
  Rect inset(const Insets& i) const {
    return {x + i.l, y + i.t, std::max(0.f, w - i.l - i.r), std::max(0.f, h - i.t - i.b)};
  }
  Rect intersect(const Rect& o) const {
    float nx = std::max(x, o.x), ny = std::max(y, o.y);
    float nr = std::min(r(), o.r()), nb = std::min(b(), o.b());
    return {nx, ny, std::max(0.f, nr - nx), std::max(0.f, nb - ny)};
  }
  bool intersects(const Rect& o) const { return x < o.r() && o.x < r() && y < o.b() && o.y < b(); }
  bool operator==(const Rect&) const = default;
};

struct Color {
  float r = 0, g = 0, b = 0, a = 1;

  static constexpr Color rgb(uint32_t v, float alpha = 1.f) {
    return {((v >> 16) & 255) / 255.f, ((v >> 8) & 255) / 255.f, (v & 255) / 255.f, alpha};
  }
  constexpr Color withAlpha(float na) const { return {r, g, b, na}; }
  constexpr Color fade(float k) const { return {r, g, b, a * k}; }
  bool operator==(const Color&) const = default;
};

inline Color mix(Color a, Color b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

inline constexpr Color kTransparent{0, 0, 0, 0};
inline constexpr Color kWhite{1, 1, 1, 1};
inline constexpr Color kBlack{0, 0, 0, 1};

inline float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }

// UTF-8 <-> UTF-16.
std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view text);

// printf-style formatting into a std::wstring.
std::wstring fmt(const wchar_t* format, ...);

// Seconds since an arbitrary start, from the high-resolution performance counter.
double nowSeconds();

// Appends a timestamped line to %LOCALAPPDATA%\WirelessCam\pc.log.
void log(std::wstring_view line);

}  // namespace ui
