// Shared workspace panel with a compact tool strip and body.
#pragma once

#include "ui/Controls.h"

namespace app {

class Panel : public ui::Widget {
 public:
  Panel(int number, std::wstring title);

  // Header row: tool icon and title come first.
  ui::Box* header() const { return header_; }
  ui::Label* title() const { return title_; }
  template <class T>
  T* setBody(std::unique_ptr<T> body) {
    T* raw = body.get();
    if (body_) removeChild(body_);
    body_ = addChild(std::move(body));
    return raw;
  }
  ui::Widget* body() const { return body_; }

  void layout() override;
  void paint(ui::Canvas& c) override;
  void paintOver(ui::Canvas& c) override;

  static constexpr float kHeaderHeight = 32;

 private:
  ui::Box* header_;
  ui::Label* title_;
  ui::Widget* body_ = nullptr;
};

class PanelIcon : public ui::Widget {
 public:
  explicit PanelIcon(ui::Icon icon, int panelOrder = 0) : icon_(icon), order_(panelOrder) {}
  ui::Size measure(float) override { return {15, 15}; }
  void paint(ui::Canvas& c) override;
  bool acceptsMouse() const override { return false; }

 private:
  ui::Icon icon_;
  int order_;
};

// A thin horizontal rule under a heading, like ".sec" in the mockup.
class SectionTitle : public ui::Widget {
 public:
  explicit SectionTitle(std::wstring text) : text_(std::move(text)) {}
  ui::Size measure(float w) override { return {w, 30}; }
  void paint(ui::Canvas& c) override;
  bool acceptsMouse() const override { return false; }

 private:
  std::wstring text_;
};

// A box with a top border line (panel footers and bottom bars).
class Bar : public ui::Box {
 public:
  using ui::Box::Box;
  void paint(ui::Canvas& c) override;
};

}  // namespace app
