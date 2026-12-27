// One unedited source in a private transport. Only append() changes the timeline.
#pragma once

#include "app/Editor.h"
#include "app/Panel.h"

namespace app {

class PreviewPanel;

class SourceMonitor final : public ui::Widget {
 public:
  SourceMonitor(Model& project, Editor& timeline, HWND hwnd, UINT message);
  void activate(bool value);
  void refresh(bool force = false);
  void tick();
  void onMessage();
  void frameReady();
  bool shortcut(const ui::KeyEvent& e);
  void append(int slot = -1);
  bool active() const { return active_; }
  bool ready() const;
  double displayedTime() const;
  bool photo() const;
  double in() const { return in_; }
  double out() const { return out_ < 0 ? source_.timelineLength() : out_; }
  const Model& source() const { return source_; }
  Editor& transport() { return transport_; }
  std::function<void()> onAppend;
  void layout() override;
  bool acceptsMouse() const override { return false; }

 private:
  void updateBar();
  void mark(bool left);
  void resetRange();
  Model& project_;
  Editor& timeline_;
  Model source_;
  Editor transport_;
  PreviewPanel* viewer_;
  ui::Box* bar_;
  ui::Button *markIn_, *markOut_, *reset_, *append_;
  ui::Label* range_;
  bool active_ = false;
  double in_ = 0, out_ = -1;
};
}  // namespace app
