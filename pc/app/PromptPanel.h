// Panel 3: teleprompter. The same view is used in the pop-out window.
#pragma once

#include "app/AppModel.h"
#include "app/Panel.h"
#include "ui/TextEdit.h"

namespace app {

// Scrolling script with a reading band at one third of the height.
class TeleprompterView : public ui::Widget {
 public:
  TeleprompterView(PromptState& state, float scale, ui::Color background);
  void paint(ui::Canvas& c) override;
  bool onWheel(const ui::MouseEvent& e) override;
  bool onMouseDown(const ui::MouseEvent& e) override;
  bool clickToggles = false;  // in the pop-out window a click starts/stops scrolling

 private:
  void build(float width, float size);
  PromptState& s_;
  float scale_;
  ui::Color bg_;
  struct Para {
    ui::ComPtr<IDWriteTextLayout> layout;
    float height = 0;
  };
  std::vector<Para> paras_;
  std::vector<std::wstring> built_;
  float builtWidth_ = 0, builtSize_ = 0, total_ = 0;
  float scrollRange_ = 0, lineHeight_ = 0;
};

class PromptPanel : public Panel {
 public:
  explicit PromptPanel(Model& model);
  bool saveDraft(const std::wstring& path, bool force);
  void restoreDraft(const std::wstring& text, bool editing, bool recovered);
  std::function<void()> onSave;
  void setEditing(bool on);
  void setPoppedOut(bool on);  // shows a placeholder while the pop-out window is open
  bool openPath(const std::wstring& path);  // reads a .txt/.docx script (through the Rust core)
  std::function<void()> onPopOut;
  std::function<void()> onPopIn;

  bool onKeyDown(const ui::KeyEvent& e) override;
  void paint(ui::Canvas& c) override;

 private:
  double draftDue_ = 0;
  bool saveFailed_ = false;
  void changed();
  void openFile();
  Model& model_;
  PromptState& p_;
  TeleprompterView* view_;
  ui::TextEdit* editor_;
  ui::Widget* popped_;
  ui::Button* edit_;
  ui::Button* pop_;
  ui::Button* play_;
  ui::Label* speedText_;
};

}  // namespace app
