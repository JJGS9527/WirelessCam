// Multi-line plain-text editor: caret, selection, clipboard, undo/redo, mouse selection
// (double click = word, triple click = paragraph) and IME composition drawn inline.
#pragma once

#include "ui/Widget.h"

#include <functional>
#include <string>
#include <vector>

namespace ui {

class TextEdit : public Widget {
 public:
  TextEdit();
  ~TextEdit() override;

  void setText(std::wstring text);  // clears undo history
  const std::wstring& text() const { return text_; }
  void selectAll();
  void setCaretPos(size_t pos);

  Font font{15, 400};
  float lineSpacing = 1.5f;  // line height as a multiple of the font size
  Insets pad{10, 8, 10, 8};
  Color background = Color::rgb(0x1b1d21);
  std::wstring placeholder;
  std::function<void()> onChange;
  // Single line: no line breaks, centred vertically, Enter calls onSubmit.
  bool multiline = true;
  size_t maxLength = 0;                    // 0 = no limit
  std::function<bool(wchar_t)> allowChar;  // characters that may be typed or pasted
  std::function<void()> onSubmit;

  bool focusable() const override { return true; }
  bool wantsTextInput() const override { return true; }
  Cursor cursor() const override { return Cursor::IBeam; }
  void layout() override;
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override;
  void onMouseMove(const MouseEvent& e) override;
  void onMouseUp(const MouseEvent& e) override;
  bool onWheel(const MouseEvent& e) override;
  bool onKeyDown(const KeyEvent& e) override;
  bool onText(std::wstring_view s) override;
  void onFocus(bool focused) override;
  void imeComposition(const std::wstring& text, int cursor) override;
  void imeCommit(const std::wstring& text) override;
  Rect caretRect() const override;

 private:
  enum class Edit { None, Typing, Deleting, Other };
  struct UndoState {
    std::wstring text;
    size_t caret, anchor;
  };

  void ensureLayout() const;
  void layoutChanged();
  size_t selStart() const { return std::min(caret_, anchor_); }
  size_t selEnd() const { return std::max(caret_, anchor_); }
  bool hasSelection() const { return caret_ != anchor_; }
  void replaceSelection(std::wstring_view s, Edit kind);
  void setCaret(size_t pos, bool extend, bool keepColumn = false);
  void pushUndo(Edit kind);
  void undo();
  void redo();
  void copy() const;
  void cut();
  void paste();
  size_t prevChar(size_t i) const;
  size_t nextChar(size_t i) const;
  size_t prevWord(size_t i) const;
  size_t nextWord(size_t i) const;
  size_t wordStart(size_t i) const;
  size_t wordEnd(size_t i) const;
  size_t lineStart(size_t i) const;
  size_t lineEnd(size_t i) const;
  size_t verticalMove(size_t i, int lines) const;
  size_t hit(Point p) const;
  Point caretPoint(size_t displayPos, float* height) const;  // layout coordinates
  size_t displayCaret() const { return caret_ + (comp_.empty() ? 0 : static_cast<size_t>(compCursor_)); }
  Rect textArea() const;
  float lineHeight() const { return font.size * lineSpacing; }
  float contentHeight() const;
  void clampScroll();
  void scrollToCaret();
  void restartBlink();
  void stopBlink();
  void changed();

  std::wstring text_;
  size_t caret_ = 0, anchor_ = 0;
  std::wstring comp_;
  int compCursor_ = 0;
  float scroll_ = 0;
  float preferredX_ = -1;
  mutable ComPtr<IDWriteTextLayout> layout_;
  mutable bool layoutDirty_ = true;
  mutable float layoutWidth_ = 0;
  std::vector<UndoState> undo_, redo_;
  Edit lastEdit_ = Edit::None;
  double lastEditTime_ = 0;
  bool caretOn_ = true;
  int blinkTimer_ = 0;
  bool selecting_ = false;
  int dragClicks_ = 1;
  size_t dragFrom_ = 0, dragTo_ = 0;
};

}  // namespace ui
