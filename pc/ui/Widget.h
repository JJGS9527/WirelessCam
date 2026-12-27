// Widget tree: every widget has absolute bounds in window coordinates (DIP), paints itself with a
// Canvas and receives mouse/keyboard events from its Window.
#pragma once

#include "ui/Base.h"
#include "ui/Gfx.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ui {

class Window;

enum class Cursor { Arrow, Hand, IBeam, SizeWE, SizeNS, Cross };

struct MouseEvent {
  Point pos;        // window coordinates
  int button = 0;   // 0 left, 1 right, 2 middle
  int clicks = 1;   // 2 = double click, 3 = triple click
  float wheel = 0;  // wheel notches, positive = away from the user
  bool horizontal = false;  // horizontal wheel (tilt / touchpad)
  bool ctrl = false, shift = false, alt = false;
  bool cancelled = false;  // lost capture, e.g. Alt+Tab
};

struct KeyEvent {
  unsigned vk = 0;  // Windows virtual-key code
  bool ctrl = false, shift = false, alt = false;
  bool repeat = false;
};

class Widget {
 public:
  Widget() = default;
  virtual ~Widget();
  Widget(const Widget&) = delete;
  Widget& operator=(const Widget&) = delete;

  // ---- tree
  template <class T, class... Args>
  T* add(Args&&... args) {
    auto w = std::make_unique<T>(std::forward<Args>(args)...);
    T* raw = w.get();
    addChild(std::move(w));
    return raw;
  }
  Widget* addChild(std::unique_ptr<Widget> child);
  void removeChild(Widget* child);  // deletion is deferred until the current event is done
  void clearChildren();
  Widget* parent() const { return parent_; }
  Window* window() const { return window_; }
  const std::vector<std::unique_ptr<Widget>>& children() const { return children_; }

  // ---- geometry
  const Rect& bounds() const { return bounds_; }
  void setBounds(const Rect& r);  // sets bounds and lays out the children
  virtual void layout() {}
  // Preferred size; availWidth helps widgets that wrap text.
  virtual Size measure(float availWidth);
  // Asks the window to lay out the whole tree again before the next frame.
  void requestLayout();

  // Layout parameters used by Box.
  struct LayoutParams {
    float fixed = -1;   // fixed size along the box direction (-1 = use measure())
    float flex = 0;     // share of the free space along the box direction
    float shrink = 0;   // share of the overflow taken away when the children do not fit
    float minSize = 0;  // minimum for flexible and shrinking children
    std::optional<Align> cross;  // alignment across the box direction (default from the box)
    float crossSize = -1;        // fixed size across the box direction
  } lp;

  // ---- state
  bool visible() const { return visible_; }
  void setVisible(bool v);
  bool enabled() const;  // false if this widget or any parent is disabled
  void setEnabled(bool e);
  bool hovered() const { return hovered_; }
  bool pressed() const { return pressed_; }
  bool focused() const;
  std::wstring tooltip;
  bool clip = false;  // clip children to the bounds
  // Keep the painted subtree in a bitmap and repaint it only after invalidate()/animate() was
  // called on it or a descendant, or after Window::invalidate() (used for whole panels).
  bool cached = false;

  virtual bool acceptsMouse() const { return true; }  // false: mouse goes to the widget below
  virtual bool focusable() const { return false; }
  virtual bool wantsTextInput() const { return false; }  // turns on the IME, blocks shortcuts
  virtual Cursor cursor() const { return Cursor::Arrow; }

  // ---- painting
  virtual void paint(Canvas&) {}      // before the children
  virtual void paintOver(Canvas&) {}  // after the children
  virtual void paintAll(Canvas& c);

  // ---- events; return true when handled
  virtual Widget* hitTest(Point p);
  virtual bool onMouseDown(const MouseEvent&) { return false; }  // true = capture the mouse until release
  virtual void onMouseUp(const MouseEvent&) {}
  virtual void onMouseMove(const MouseEvent&) {}
  virtual void onMouseEnter() {}
  virtual void onMouseLeave() {}
  virtual bool onWheel(const MouseEvent&) { return false; }
  virtual bool onKeyDown(const KeyEvent&) { return false; }
  virtual bool onText(std::wstring_view) { return false; }
  virtual void onFocus(bool) {}
  // IME (only for widgets that want text input)
  virtual void imeComposition(const std::wstring&, int /*cursor*/) {}
  virtual void imeCommit(const std::wstring& text) { onText(text); }
  virtual Rect caretRect() const { return {}; }

  void invalidate();  // this widget needs repainting
  void animate();     // repaint this widget again on the next frame (call from paint())

 protected:
  Rect bounds_;

 private:
  friend class Window;
  void attach(Window* w);
  void markDirty();

  Widget* parent_ = nullptr;
  Window* window_ = nullptr;
  std::vector<std::unique_ptr<Widget>> children_;
  bool visible_ = true;
  bool enabled_ = true;
  bool hovered_ = false;
  bool pressed_ = false;

  // Bitmap cache (see `cached`), owned and refreshed by the Window.
  bool dirty_ = true;
  ComPtr<ID2D1Bitmap1> cache_;
  int cacheX_ = 0, cacheY_ = 0;
  unsigned cacheW_ = 0, cacheH_ = 0;
  float cacheScale_ = 0;
  unsigned cacheGeneration_ = 0;
};

// Lays out children in a row or a column, like a minimal CSS flexbox.
class Box : public Widget {
 public:
  enum class Dir { Row, Column };
  explicit Box(Dir d = Dir::Row, float gap = 0, Insets pad = {}) : dir(d), gap(gap), pad(pad) {}

  Dir dir;
  float gap;
  Insets pad;
  Align justify = Align::Start;  // main-axis placement when no child is flexible
  Color background = kTransparent;
  Color border = kTransparent;
  float radius = 0;

  bool acceptsMouse() const override { return background.a > 0; }
  void layout() override;
  Size measure(float availWidth) override;
  void paint(Canvas& c) override;

 private:
  Align crossOf(const Widget* w) const;
};

// Empty flexible space (or fixed space with lp.fixed).
class Spacer : public Widget {
 public:
  explicit Spacer(float flex = 1) { lp.flex = flex; }
  bool acceptsMouse() const override { return false; }
};

}  // namespace ui
