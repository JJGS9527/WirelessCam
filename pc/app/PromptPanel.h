// The dock, pop-out and live monitor share a single script and reading position.
#pragma once

#include "app/AppModel.h"
#include "app/Panel.h"
#include "ui/TextEdit.h"

namespace app {

// Scrolling script with a reading band at one third of the height.
class TeleprompterView : public ui::Widget {
 public:
  enum class Style { Dock, Popout, Overlay };
  explicit TeleprompterView(PromptState& state, Style style = Style::Dock);
  void placeOverlay(ui::Rect viewport, ui::Rect picture);
  void paint(ui::Canvas& c) override;
  void layout() override;
  ui::Cursor cursor() const override;
  bool onWheel(const ui::MouseEvent& e) override;
  bool onMouseDown(const ui::MouseEvent& e) override;
  std::function<void(bool persist)> onChanged;

 private:
  void build(float width, float size);
  size_t currentLine() const;
  float offset() const;
  void seek(float y);
  void advance();
  void paintOverlay(ui::Canvas& c);
  PromptState& s_;
  Style style_;
  ui::Widget* grip_ = nullptr;
  ui::Button* play_ = nullptr;
  float travel_ = 0, overlaySize_ = 0;
  double units_ = 0;
  struct Para {
    ui::ComPtr<IDWriteTextLayout> layout;
    float top = 0, height = 0;
  };
  struct Line { float y; double position; size_t paragraph; };
  std::vector<Para> paras_;
  std::vector<Line> lines_;
  unsigned revision_ = 0;
  float builtWidth_ = 0, builtSize_ = 0;
  float scrollRange_ = 0, lineHeight_ = 0;
};

class PromptPanel : public Panel {
 public:
  explicit PromptPanel(Model& model);
  bool saveDraft(const std::wstring& path, bool force);
  void restoreDraft(const std::wstring& text, bool editing, bool recovered);
  std::function<void()> onSave;
  std::function<void()> onRefresh;
  void toggleOverlay();
  void refresh(bool persist);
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
  ui::CheckBox* overlay_;
  ui::Label* speedText_;
};

}  // namespace app
