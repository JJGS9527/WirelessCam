// The fourth panel while editing. Its controls always act on the selected take.
#pragma once

#include "app/Editor.h"
#include "app/Panel.h"

namespace app {

class ClipPanel : public Panel {
 public:
  ClipPanel(Model& model, Editor& editor);
  void refresh();
  std::function<void()> onImport;
  std::function<void()> onRelink;

 private:
  void select(int delta);
  void locate(bool first);
  Model& model_;
  Editor& editor_;
  ui::Button *prev_, *next_, *reset_, *start_, *end_, *export_, *relink_, *resetGain_;
  ui::Button *step_[4];
  ui::Slider* gain_;
  ui::Label *file_, *format_, *duration_, *in_, *out_, *sound_, *level_, *markers_;
  ui::Box *empty_, *content_;
  int volumeTake_ = -1;
};

}  // namespace app
