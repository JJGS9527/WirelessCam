// Standard controls, drawn in the style of docs/ui-mockup.html.
#pragma once

#include "ui/Widget.h"

#include <functional>
#include <string>
#include <vector>

namespace ui {

class Label : public Widget {
 public:
  explicit Label(std::wstring text = {}, Font font = theme::fontBase, Color color = theme::text);
  void setText(std::wstring text);
  const std::wstring& text() const { return text_; }

  Font font;
  Color color;
  Align align = Align::Start;
  Align valign = Align::Center;
  bool wrap = false;

  Size measure(float availWidth) override;
  void paint(Canvas& c) override;
  bool acceptsMouse() const override { return !tooltip.empty(); }

 private:
  std::wstring text_;
};

class Button : public Widget {
 public:
  explicit Button(std::wstring text, std::function<void()> onClick = {});
  explicit Button(Icon icon, std::function<void()> onClick = {});
  void setText(std::wstring text);
  void setIcon(Icon icon);
  void setOn(bool on);
  bool isOn() const { return on_; }

  bool flat = false;  // no background or border until hovered
  Font font = theme::fontSmall;
  float padX = 9;
  float iconSize = 12;
  Color textColor = theme::text;
  std::function<void()> onClick;

  Size measure(float availWidth) override;
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override { return e.button == 0; }
  void onMouseUp(const MouseEvent& e) override;
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  std::wstring text_;
  Icon icon_ = Icon::None;
  bool on_ = false;
};

// A row of mutually exclusive options (".seg" in the mockup).
class Segmented : public Widget {
 public:
  Segmented(std::vector<std::wstring> items, int selected = 0, std::function<void(int)> onChange = {});
  int selected() const { return selected_; }
  void setSelected(int index, bool notify = false);
  void setItems(std::vector<std::wstring> items, int selected);
  const std::vector<std::wstring>& items() const { return items_; }

  Font font = theme::fontSmall;
  float padX = 10;
  std::function<void(int)> onChange;

  Size measure(float availWidth) override;
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override;
  void onMouseMove(const MouseEvent& e) override;
  void onMouseLeave() override;
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  std::vector<float> edges() const;  // x of each item's left edge, plus the right end
  int itemAt(float x) const;
  std::vector<std::wstring> items_;
  int selected_;
  int hoverItem_ = -1;
};

// Tabs above a list (".tab" in the mockup).
class TabStrip : public Widget {
 public:
  TabStrip(std::vector<std::wstring> items, int selected = 0, std::function<void(int)> onChange = {});
  void setSelected(int index) {
    if (index < 0 || index >= static_cast<int>(items_.size()) || selected_ == index) return;
    selected_ = index;
    invalidate();
  }
  int selected() const { return selected_; }
  std::function<void(int)> onChange;

  Size measure(float availWidth) override;
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override;
  void onMouseMove(const MouseEvent& e) override;
  void onMouseLeave() override;
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  Rect itemRect(size_t i) const;
  std::vector<std::wstring> items_;
  int selected_;
  int hoverItem_ = -1;
};

class Slider : public Widget {
 public:
  Slider(float min, float max, float value, std::function<void(float)> onChange = {});
  float value() const { return value_; }
  void setValue(float v, bool notify = false);
  float fraction() const;

  float min, max;
  float step = 0;  // 0 = continuous
  std::function<void(float)> onChange;
  std::function<void(float)> onRelease;  // after a drag ends
  // Custom track painter (for example a color-temperature gradient); no fill is drawn then.
  std::function<void(Canvas&, const Rect&)> trackPainter;

  Size measure(float) override { return {80, 16}; }
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override;
  void onMouseMove(const MouseEvent& e) override;
  void onMouseUp(const MouseEvent& e) override;
  Cursor cursor() const override { return Cursor::Hand; }

 protected:
  void setFromX(float x);

 private:
  Rect track() const;
  float value_;
};

class Toggle : public Widget {
 public:
  explicit Toggle(bool on = false, std::function<void(bool)> onChange = {});
  bool isOn() const { return on_; }
  void setOn(bool on, bool notify = false);
  std::function<void(bool)> onChange;

  Size measure(float) override { return {30, 16}; }
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override { return e.button == 0; }
  void onMouseUp(const MouseEvent& e) override;
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  bool on_;
  float knob_;  // 0..1, animated
};

class CheckBox : public Widget {
 public:
  CheckBox(std::wstring text, bool checked = false, std::function<void(bool)> onChange = {});
  bool isChecked() const { return checked_; }
  void setChecked(bool c, bool notify = false);
  std::function<void(bool)> onChange;
  Font font = theme::fontSmall;

  Size measure(float) override;
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override { return e.button == 0; }
  void onMouseUp(const MouseEvent& e) override;
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  std::wstring text_;
  bool checked_;
};

class ProgressBar : public Widget {
 public:
  explicit ProgressBar(float value = 0, Color color = theme::warn) : value(value), color(color) {}
  float value;
  Color color;
  Size measure(float) override { return {40, 3}; }
  void paint(Canvas& c) override;
  bool acceptsMouse() const override { return false; }
};

// Drop-down list (".dd" in the mockup); the list opens in the window's popup layer.
class ComboBox : public Widget {
 public:
  ComboBox(std::vector<std::wstring> items, int selected = 0, std::function<void(int)> onChange = {});
  ~ComboBox() override;
  int selected() const { return selected_; }
  void setSelected(int index, bool notify = false);
  void setItems(std::vector<std::wstring> items, int selected);
  const std::vector<std::wstring>& items() const { return items_; }

  Font font = theme::fontSmall;
  std::function<void(int)> onChange;

  Size measure(float) override { return {120, theme::controlHeight}; }
  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override;
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  std::vector<std::wstring> items_;
  int selected_;
  bool open_ = false;
};

// The list shown by ComboBox.
class PopupList : public Widget {
 public:
  static constexpr float kItemHeight = 26;
  static constexpr float kPad = 4;
  PopupList(std::vector<std::wstring> items, int selected, std::function<void(int)> onPick, Font font);

  void paint(Canvas& c) override;
  bool onMouseDown(const MouseEvent& e) override { return e.button == 0; }
  void onMouseMove(const MouseEvent& e) override;
  void onMouseUp(const MouseEvent& e) override;
  void onMouseLeave() override;
  bool onKeyDown(const KeyEvent& e) override;
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  int itemAt(Point p) const;
  std::vector<std::wstring> items_;
  int selected_;
  int hover_;
  std::function<void(int)> onPick_;
  Font font_;
};

// Vertical scrolling container with a thin overlay scroll bar.
class ScrollView : public Widget {
 public:
  explicit ScrollView(std::unique_ptr<Widget> content);
  Widget* content() const { return content_; }
  Insets pad;

  float scroll() const { return scroll_; }
  void scrollTo(float y, bool smooth = false);
  void scrollIntoView(const Rect& r);

  void layout() override;
  Widget* hitTest(Point p) override;
  void paintAll(Canvas& c) override;
  bool onWheel(const MouseEvent& e) override;
  bool onMouseDown(const MouseEvent& e) override;
  void onMouseMove(const MouseEvent& e) override;
  void onMouseUp(const MouseEvent& e) override;

 private:
  float maxScroll() const;
  Rect thumb() const;
  Widget* content_;
  float scroll_ = 0, target_ = 0, contentH_ = 0;
  bool dragging_ = false;
  float dragY_ = 0, dragScroll_ = 0;
  double lastTick_ = 0;
};

}  // namespace ui
