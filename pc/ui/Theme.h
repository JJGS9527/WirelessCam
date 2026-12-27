// A neutral color surround for video, with warm accents reserved for active controls.
#pragma once

#include "ui/Base.h"

namespace ui {

struct Font {
  float size = 13;
  int weight = 400;  // DWRITE_FONT_WEIGHT: 400 normal, 600 semi-bold
  bool mono = false;
  bool operator==(const Font&) const = default;
};

namespace theme {

inline constexpr const wchar_t* fontFamily = L"Microsoft YaHei UI";

inline constexpr Color bg = Color::rgb(0x0d0e0f);
inline constexpr Color chrome = Color::rgb(0x17181a);
inline constexpr Color barActive = Color::rgb(0x292b2d);
inline constexpr Color header = Color::rgb(0x212224);
inline constexpr Color panel = Color::rgb(0x28292b);
inline constexpr Color panel2 = Color::rgb(0x353638);
inline constexpr Color field = Color::rgb(0x1a1b1d);
inline constexpr Color line = Color::rgb(0x454648);
inline constexpr Color lineSoft = Color::rgb(0x343537);
inline constexpr Color text = Color::rgb(0xe1e2e3);
inline constexpr Color dim = Color::rgb(0xa6a8ac);
inline constexpr Color accent = Color::rgb(0xff744c);
inline constexpr Color rec = Color::rgb(0xf14942);
inline constexpr Color ok = Color::rgb(0x73cf9b);
inline constexpr Color warn = Color::rgb(0xf2b653);
inline constexpr Color hover = Color::rgb(0x404143);
inline constexpr Color press = Color::rgb(0x141517);
inline constexpr Color track = Color::rgb(0x55575b);
inline constexpr Color knob = Color::rgb(0xe5e5e5);
inline constexpr Color selection = Color::rgb(0x487aa5, 0.64f);
inline constexpr Color popupBg = Color::rgb(0x303133);
inline constexpr float disabledAlpha = 0.45f;

inline constexpr Font fontBase{13, 400};
inline constexpr Font fontBold{13, 600};
inline constexpr Font fontSmall{12, 400};
inline constexpr Font fontTiny{11, 400};
inline constexpr Font fontMicro{10, 400};
inline constexpr Font timecode{14, 600, true};
inline constexpr Font timeSmall{12, 400, true};

inline constexpr float controlHeight = 24;  // buttons, dropdowns, segmented controls
inline constexpr float radius = 3;

}  // namespace theme
}  // namespace ui
