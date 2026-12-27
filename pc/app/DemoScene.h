// A local test card shared by the demo's viewer, bin and filmstrip. No external files.
#pragma once

#include "ui/Gfx.h"

namespace app {
void drawDemoScene(ui::Canvas& canvas, ui::Rect frame, int shot, double seconds);
}  // namespace app
