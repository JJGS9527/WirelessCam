// Desktop workspace, page presets and dock controls. Panels stay alive across page changes.
#pragma once

#include "app/AppModel.h"
#include "app/Panel.h"

#include <array>

namespace app {

class Editor;
class PageButton;
class DeliveryPanel;
class Divider;
class ScreenPanel;

class Workspace final : public ui::Widget {
 public:
  enum class Page { Media, Capture, Edit, Prompt, Deliver, Screen };
  Workspace(Model& model, Editor& editor);
  void setPanels(ui::Widget* files, ui::Widget* preview, ui::Widget* prompt, ui::Widget* side,
                 ui::Widget* timeline, ui::Widget* meters, ScreenPanel* screen);
  void select(Page page);
  void sync();
  void showPrompt();
  void resetLayout();
  void setPanelLayout(bool value);
  Page page() const { return page_; }
  bool delivery() const { return page_ == Page::Deliver; }
  std::function<void(int)> changeMode;
  std::function<void()> save;

  void layout() override;
  void paint(ui::Canvas& c) override;
  void paintAll(ui::Canvas& c) override;
  bool acceptsMouse() const override { return false; }

 private:
  struct Preset {
    bool media, prompt, side, meters;
    float top = 0.60f;
  };
  static Preset defaults(Page page);
  Preset& preset() { return (inPanel_ ? panelPresets_ : presets_)[static_cast<size_t>(page_)]; }
  Preset panelDefault() const;
  void layoutPanel(ui::Rect b, float top, float high);
  void toggle(bool Preset::*dock);
  void updateDocks();

  Model& model_;
  Editor& editor_;
  Page page_;
  Preset presets_[6]{};
  Preset panelPresets_[6]{};
  bool inPanel_ = false;
  std::array<ui::Widget*, 6> panels_{};
  std::array<PageButton*, 6> pages_{};
  ScreenPanel* screen_ = nullptr;
  PageButton *media_, *prompt_, *side_, *meters_, *help_, *reset_, *save_, *quick_;
  Divider* divider_;
  double spent_[6]{};
  int frames_ = 0;
  int mode_ = -1;
  int status_ = -1;
  int clipCount_ = -1;
};

class DeliveryPanel final : public Panel {
 public:
  DeliveryPanel(Model& model, Editor& editor);
  void refresh();

 private:
  Model& model_;
  Editor& editor_;
  ui::Segmented* range_;
  ui::Label *name_, *length_, *format_, *codec_, *state_;
  ui::Button *render_, *cancel_;
  ui::ProgressBar* progress_;
};

}  // namespace app
