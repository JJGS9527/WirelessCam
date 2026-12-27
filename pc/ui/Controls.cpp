#include "ui/Controls.h"

#include "ui/Window.h"

#include <windows.h>

namespace ui {

namespace {

Color brighten(Color c, float t) { return mix(c, kWhite, t); }
Color darken(Color c, float t) { return mix(c, kBlack, t); }

}  // namespace

// ---------------------------------------------------------------------------------------------
// Label

Label::Label(std::wstring text, Font font, Color color) : font(font), color(color), text_(std::move(text)) {}

void Label::setText(std::wstring text) {
  if (text == text_) return;
  bool sameSize = lp.fixed >= 0 || lp.flex > 0 ||
                  Graphics::get().measure(text, font).w == Graphics::get().measure(text_, font).w;
  text_ = std::move(text);
  if (sameSize && !wrap) {
    invalidate();
  } else {
    requestLayout();
  }
}

Size Label::measure(float availWidth) {
  Size s = Graphics::get().measure(text_, font, wrap ? availWidth : 100000.f, wrap);
  return {std::ceil(s.w) + 1, std::ceil(s.h)};
}

void Label::paint(Canvas& c) {
  if (wrap) {
    c.textWrapped(text_, bounds_, font, color, align);
  } else {
    c.text(text_, bounds_, font, color, align, valign, true);
  }
}

// ---------------------------------------------------------------------------------------------
// Button

Button::Button(std::wstring text, std::function<void()> onClick) : onClick(std::move(onClick)), text_(std::move(text)) {}

Button::Button(Icon icon, std::function<void()> onClick) : padX(7), onClick(std::move(onClick)), icon_(icon) {}

void Button::setText(std::wstring text) {
  if (text == text_) return;
  text_ = std::move(text);
  requestLayout();
}

void Button::setIcon(Icon icon) {
  if (icon == icon_) return;
  icon_ = icon;
  requestLayout();
}

void Button::setOn(bool on) {
  if (on == on_) return;
  on_ = on;
  invalidate();
}

Size Button::measure(float) {
  float w = 0;
  if (!text_.empty()) w += std::ceil(Graphics::get().measure(text_, font).w);
  if (icon_ != Icon::None) w += iconSize + (text_.empty() ? 0 : 5);
  return {w + 2 * padX, theme::controlHeight};
}

void Button::paint(Canvas& c) {
  const Rect& r = bounds_;
  bool hot = hovered();
  bool down = pressed() && hot;
  Color bg, border, fg = textColor;
  if (on_) {
    bg = down ? theme::press : hot ? Color::rgb(0x5a382f) : Color::rgb(0x392d29);
    border = theme::accent;
    fg = Color::rgb(0xff997b);
  } else if (flat) {
    bg = down ? theme::press : hot ? theme::hover : kTransparent;
    border = kTransparent;
  } else {
    bg = down ? theme::press : hot ? theme::hover : theme::panel2;
    border = hot ? Color::rgb(0x66686a) : Color::rgb(0x191a1b);
  }
  c.fillRound(r, theme::radius, bg);
  if (border.a > 0) c.strokeRound(r, theme::radius, border);

  float textW = text_.empty() ? 0 : std::ceil(Graphics::get().measure(text_, font).w) + 1;
  float iconW = icon_ == Icon::None ? 0 : iconSize;
  float gap = (textW > 0 && iconW > 0) ? 5.f : 0.f;
  float x = c.snap(r.cx() - (iconW + gap + textW) * 0.5f);
  if (iconW > 0) {
    c.icon(icon_, {x, r.cy() - iconSize * 0.5f, iconSize, iconSize}, fg);
    x += iconW + gap;
  }
  if (textW > 0) c.text(text_, {x, r.y, textW, r.h}, font, fg, Align::Start, Align::Center, false);
}

void Button::onMouseUp(const MouseEvent& e) {
  if (bounds_.contains(e.pos) && onClick) {
    auto cb = onClick;  // the handler may destroy this button
    cb();
  }
}

// ---------------------------------------------------------------------------------------------
// Segmented

Segmented::Segmented(std::vector<std::wstring> items, int selected, std::function<void(int)> onChange)
    : onChange(std::move(onChange)), items_(std::move(items)), selected_(selected) {}

void Segmented::setSelected(int index, bool notify) {
  if (index == selected_) return;
  selected_ = index;
  invalidate();
  if (notify && onChange) onChange(index);
}

void Segmented::setItems(std::vector<std::wstring> items, int selected) {
  selected_ = selected;
  hoverItem_ = -1;
  if (items == items_) {
    invalidate();
    return;
  }
  items_ = std::move(items);
  requestLayout();
}

Size Segmented::measure(float) {
  float w = 0;
  for (const auto& s : items_) w += std::ceil(Graphics::get().measure(s, font).w) + 2 * padX;
  return {w + static_cast<float>(items_.size()), theme::controlHeight};
}

std::vector<float> Segmented::edges() const {
  std::vector<float> widths;
  float total = 0;
  for (const auto& s : items_) {
    widths.push_back(std::ceil(Graphics::get().measure(s, font).w) + 2 * padX);
    total += widths.back();
  }
  std::vector<float> e{bounds_.x};
  float k = total > 0 ? bounds_.w / total : 1.f;
  for (float w : widths) e.push_back(e.back() + w * k);
  return e;
}

int Segmented::itemAt(float x) const {
  auto e = edges();
  for (size_t i = 0; i + 1 < e.size(); ++i) {
    if (x >= e[i] && x < e[i + 1]) return static_cast<int>(i);
  }
  return -1;
}

void Segmented::paint(Canvas& c) {
  const Rect& r = bounds_;
  auto e = edges();
  c.fillRound(r, theme::radius, theme::field);
  for (size_t i = 0; i < items_.size(); ++i) {
    Rect ir{e[i], r.y, e[i + 1] - e[i], r.h};
    bool sel = static_cast<int>(i) == selected_;
    if (sel || static_cast<int>(i) == hoverItem_) {
      c.pushClip(c.snap(ir));
      c.fillRound(r, theme::radius, sel ? Color::rgb(0x4b4c4f) : theme::hover);
      c.popClip();
      if (sel) c.fillRect({ir.x + 5, ir.b() - 2, std::max(0.f, ir.w - 10), 1.5f}, theme::accent);
    }
    c.text(items_[i], ir, font, sel ? kWhite : theme::text, Align::Center, Align::Center, false);
    if (i > 0) c.vline(e[i], r.y, r.b(), theme::bg);
  }
  c.strokeRound(r, theme::radius, theme::bg);
}

bool Segmented::onMouseDown(const MouseEvent& e) {
  if (e.button != 0) return false;
  int i = itemAt(e.pos.x);
  if (i >= 0) setSelected(i, true);
  return true;
}

void Segmented::onMouseMove(const MouseEvent& e) {
  int i = bounds_.contains(e.pos) ? itemAt(e.pos.x) : -1;
  if (i != hoverItem_) {
    hoverItem_ = i;
    invalidate();
  }
}

void Segmented::onMouseLeave() {
  hoverItem_ = -1;
  invalidate();
}

// ---------------------------------------------------------------------------------------------
// TabStrip

TabStrip::TabStrip(std::vector<std::wstring> items, int selected, std::function<void(int)> onChange)
    : onChange(std::move(onChange)), items_(std::move(items)), selected_(selected) {}

Rect TabStrip::itemRect(size_t i) const {
  float x = bounds_.x;
  for (size_t k = 0; k < items_.size(); ++k) {
    float w = std::ceil(Graphics::get().measure(items_[k], theme::fontSmall).w) + 20;
    if (k == i) return {x, bounds_.y, w, bounds_.h};
    x += w + 2;
  }
  return {};
}

Size TabStrip::measure(float) {
  float w = 0;
  for (const auto& s : items_) w += std::ceil(Graphics::get().measure(s, theme::fontSmall).w) + 22;
  return {w, 22};
}

void TabStrip::paint(Canvas& c) {
  for (size_t i = 0; i < items_.size(); ++i) {
    Rect r = itemRect(i);
    bool sel = static_cast<int>(i) == selected_;
    if (sel) {
      c.fillRect({r.x + 6, r.b() - 2, r.w - 12, 2}, theme::accent);
    }
    Color fg = sel || static_cast<int>(i) == hoverItem_ ? theme::text : theme::dim;
    c.text(items_[i], r, theme::fontSmall, fg, Align::Center, Align::Center, false);
  }
}

bool TabStrip::onMouseDown(const MouseEvent& e) {
  if (e.button != 0) return false;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (itemRect(i).contains(e.pos) && static_cast<int>(i) != selected_) {
      selected_ = static_cast<int>(i);
      invalidate();
      if (onChange) onChange(selected_);
    }
  }
  return true;
}

void TabStrip::onMouseMove(const MouseEvent& e) {
  int h = -1;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (itemRect(i).contains(e.pos)) h = static_cast<int>(i);
  }
  if (h != hoverItem_) {
    hoverItem_ = h;
    invalidate();
  }
}

void TabStrip::onMouseLeave() {
  hoverItem_ = -1;
  invalidate();
}

// ---------------------------------------------------------------------------------------------
// Slider

Slider::Slider(float min, float max, float value, std::function<void(float)> onChange)
    : min(min), max(max), onChange(std::move(onChange)), value_(value) {}

float Slider::fraction() const { return max > min ? clampf((value_ - min) / (max - min), 0, 1) : 0; }

void Slider::setValue(float v, bool notify) {
  v = clampf(v, std::min(min, max), std::max(min, max));
  if (v == value_) return;
  value_ = v;
  invalidate();
  if (notify && onChange) onChange(v);
}

Rect Slider::track() const { return {bounds_.x + 6, bounds_.cy() - 1.5f, std::max(0.f, bounds_.w - 12), 3}; }

void Slider::paint(Canvas& c) {
  Rect t = track();
  float f = fraction();
  if (trackPainter) {
    trackPainter(c, t);
  } else {
    c.fillRound(t, 1.5f, theme::press);
    if (f > 0) c.fillRound({t.x, t.y, t.w * f, t.h}, 1.5f, pressed() ? theme::accent : Color::rgb(0x919397));
  }
  Point k{t.x + t.w * f, t.cy()};
  if (pressed()) c.fillCircle(k, 9, theme::accent.withAlpha(0.25f));
  c.fillCircle({k.x, k.y + 1}, 5.4f, Color::rgb(0x000000, .48f));
  c.fillCircle(k, 5, hovered() || pressed() ? kWhite : theme::knob);
}

void Slider::setFromX(float x) {
  Rect t = track();
  float f = t.w > 0 ? clampf((x - t.x) / t.w, 0, 1) : 0;
  float v = min + f * (max - min);
  if (step > 0) v = min + std::round((v - min) / step) * step;
  setValue(v, true);
}

bool Slider::onMouseDown(const MouseEvent& e) {
  if (e.button != 0) return false;
  setFromX(e.pos.x);
  return true;
}

void Slider::onMouseMove(const MouseEvent& e) {
  if (pressed()) setFromX(e.pos.x);
}

void Slider::onMouseUp(const MouseEvent&) {
  if (onRelease) onRelease(value_);
}

// ---------------------------------------------------------------------------------------------
// Toggle

Toggle::Toggle(bool on, std::function<void(bool)> onChange) : onChange(std::move(onChange)), on_(on), knob_(on ? 1.f : 0.f) {}

void Toggle::setOn(bool on, bool notify) {
  if (on == on_) return;
  on_ = on;
  invalidate();
  if (notify && onChange) onChange(on);
}

void Toggle::paint(Canvas& c) {
  float target = on_ ? 1.f : 0.f;
  if (knob_ != target) {
    knob_ = target > knob_ ? std::min(target, knob_ + 0.2f) : std::max(target, knob_ - 0.2f);
    animate();
  }
  Rect r{bounds_.x, bounds_.cy() - 8, 30, 16};
  c.fillRound(r, 8, mix(Color::rgb(0x454a52), theme::accent, knob_));
  Color k = mix(Color::rgb(0xcfd3da), kWhite, knob_);
  c.fillCircle({r.x + 8 + knob_ * 14, r.cy()}, 6, hovered() ? kWhite : k);
}

void Toggle::onMouseUp(const MouseEvent& e) {
  if (bounds_.contains(e.pos)) setOn(!on_, true);
}

// ---------------------------------------------------------------------------------------------
// CheckBox

CheckBox::CheckBox(std::wstring text, bool checked, std::function<void(bool)> onChange)
    : onChange(std::move(onChange)), text_(std::move(text)), checked_(checked) {}

void CheckBox::setChecked(bool c, bool notify) {
  if (c == checked_) return;
  checked_ = c;
  invalidate();
  if (notify && onChange) onChange(c);
}

Size CheckBox::measure(float) { return {13 + 5 + std::ceil(Graphics::get().measure(text_, font).w) + 1, 18}; }

void CheckBox::paint(Canvas& c) {
  Rect box{bounds_.x, bounds_.cy() - 6.5f, 13, 13};
  box = c.snap(box);
  if (checked_) {
    c.fillRound(box, 3, hovered() ? brighten(theme::accent, 0.12f) : theme::accent);
    c.icon(Icon::Check, box.inset(1), kWhite);
  } else {
    c.fillRound(box, 3, hovered() ? theme::hover : theme::panel2);
    c.strokeRound(box, 3, theme::line);
  }
  c.text(text_, {bounds_.x + 18, bounds_.y, bounds_.w - 18, bounds_.h}, font, theme::text);
}

void CheckBox::onMouseUp(const MouseEvent& e) {
  if (bounds_.contains(e.pos)) setChecked(!checked_, true);
}

// ---------------------------------------------------------------------------------------------
// ProgressBar

void ProgressBar::paint(Canvas& c) {
  Rect r{bounds_.x, bounds_.cy() - 1.5f, bounds_.w, 3};
  c.fillRound(r, 1.5f, Color::rgb(0x3a3d43));
  float v = clampf(value, 0, 1);
  if (v > 0) c.fillRound({r.x, r.y, r.w * v, r.h}, 1.5f, color);
}

// ---------------------------------------------------------------------------------------------
// ComboBox and PopupList

ComboBox::ComboBox(std::vector<std::wstring> items, int selected, std::function<void(int)> onChange)
    : onChange(std::move(onChange)), items_(std::move(items)), selected_(selected) {}

ComboBox::~ComboBox() {
  // The open list calls back into this box, so it must not outlive it.
  if (open_ && window()) window()->closePopup();
}

void ComboBox::setSelected(int index, bool notify) {
  if (index == selected_) return;
  selected_ = index;
  invalidate();
  if (notify && onChange) onChange(index);
}

void ComboBox::setItems(std::vector<std::wstring> items, int selected) {
  items_ = std::move(items);
  selected_ = selected;
  invalidate();
}

void ComboBox::paint(Canvas& c) {
  const Rect& r = bounds_;
  c.fillRound(r, theme::radius, hovered() || open_ ? theme::hover : theme::field);
  c.strokeRound(r, theme::radius, open_ ? theme::accent : theme::bg);
  std::wstring_view label = selected_ >= 0 && selected_ < static_cast<int>(items_.size()) ? std::wstring_view(items_[selected_])
                                                                                           : std::wstring_view(L"");
  c.text(label, {r.x + 8, r.y, std::max(0.f, r.w - 30), r.h}, font, theme::text);
  c.icon(Icon::Chevron, {r.r() - 20, r.cy() - 5, 10, 10}, theme::dim);
}

bool ComboBox::onMouseDown(const MouseEvent& e) {
  if (e.button != 0) return false;
  Window* w = window();
  if (!w || items_.empty()) return true;
  float h = static_cast<float>(items_.size()) * PopupList::kItemHeight + 2 * PopupList::kPad;
  Size ws = w->clientSize();
  Rect pr{bounds_.x, bounds_.b() + 2, std::max(bounds_.w, 120.f), h};
  if (pr.b() > ws.h - 4) pr.y = bounds_.y - 2 - h >= 4 ? bounds_.y - 2 - h : std::max(4.f, ws.h - 4 - h);
  if (pr.r() > ws.w - 4) pr.x = std::max(4.f, ws.w - 4 - pr.w);
  auto list = std::make_unique<PopupList>(items_, selected_, [this](int i) { setSelected(i, true); }, font);
  list->setBounds(pr);
  open_ = true;
  w->openPopup(std::move(list), [this] {
    open_ = false;
    invalidate();
  });
  return true;
}

PopupList::PopupList(std::vector<std::wstring> items, int selected, std::function<void(int)> onPick, Font font)
    : items_(std::move(items)), selected_(selected), hover_(selected), onPick_(std::move(onPick)), font_(font) {}

int PopupList::itemAt(Point p) const {
  if (!bounds_.contains(p)) return -1;
  int i = static_cast<int>((p.y - bounds_.y - kPad) / kItemHeight);
  return i >= 0 && i < static_cast<int>(items_.size()) ? i : -1;
}

void PopupList::paint(Canvas& c) {
  const Rect& r = bounds_;
  c.fillRound({r.x + 1, r.y + 3, r.w, r.h}, 6, Color::rgb(0x000000, 0.35f));
  c.fillRound(r, 6, theme::popupBg);
  c.strokeRound(r, 6, theme::line);
  for (size_t i = 0; i < items_.size(); ++i) {
    Rect ir{r.x + kPad, r.y + kPad + static_cast<float>(i) * kItemHeight, r.w - 2 * kPad, kItemHeight};
    if (static_cast<int>(i) == hover_) c.fillRound(ir, 4, theme::hover);
    bool sel = static_cast<int>(i) == selected_;
    if (sel) c.icon(Icon::Check, {ir.x + 6, ir.cy() - 6, 12, 12}, theme::accent);
    c.text(items_[i], {ir.x + 24, ir.y, ir.w - 30, ir.h}, font_, sel ? theme::accent : theme::text);
  }
}

void PopupList::onMouseMove(const MouseEvent& e) {
  int i = itemAt(e.pos);
  if (i != hover_ && i >= 0) {
    hover_ = i;
    invalidate();
  }
}

void PopupList::onMouseLeave() { invalidate(); }

void PopupList::onMouseUp(const MouseEvent& e) {
  int i = itemAt(e.pos);
  if (i < 0) return;
  auto pick = onPick_;
  Window* w = window();
  if (w) w->closePopup();  // deletion is deferred, so this object stays valid here
  if (pick) pick(i);
}

bool PopupList::onKeyDown(const KeyEvent& e) {
  int n = static_cast<int>(items_.size());
  if (e.vk == VK_DOWN || e.vk == VK_UP) {
    hover_ = std::clamp(hover_ + (e.vk == VK_DOWN ? 1 : -1), 0, n - 1);
    invalidate();
    return true;
  }
  if ((e.vk == VK_RETURN || e.vk == VK_SPACE) && hover_ >= 0) {
    auto pick = onPick_;
    int i = hover_;
    if (Window* w = window()) w->closePopup();
    if (pick) pick(i);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------
// ScrollView

ScrollView::ScrollView(std::unique_ptr<Widget> content) {
  content_ = addChild(std::move(content));
  clip = true;
}

float ScrollView::maxScroll() const { return std::max(0.f, contentH_ - (bounds_.h - pad.t - pad.b)); }

void ScrollView::layout() {
  float w = std::max(0.f, bounds_.w - pad.l - pad.r);
  float viewH = std::max(0.f, bounds_.h - pad.t - pad.b);
  contentH_ = content_->measure(w).h;
  target_ = clampf(target_, 0, maxScroll());
  scroll_ = clampf(scroll_, 0, maxScroll());
  content_->setBounds({bounds_.x + pad.l, bounds_.y + pad.t - scroll_, w, std::max(contentH_, viewH)});
}

void ScrollView::scrollTo(float y, bool smooth) {
  target_ = clampf(y, 0, maxScroll());
  if (!smooth) {
    scroll_ = target_;
    layout();
  }
  invalidate();
}

void ScrollView::scrollIntoView(const Rect& r) {
  float top = bounds_.y + pad.t, bottom = bounds_.b() - pad.b;
  if (r.y < top) {
    scrollTo(scroll_ - (top - r.y));
  } else if (r.b() > bottom) {
    scrollTo(scroll_ + (r.b() - bottom));
  }
}

Rect ScrollView::thumb() const {
  float viewH = bounds_.h;
  float th = std::max(24.f, viewH * viewH / std::max(1.f, contentH_ + pad.t + pad.b));
  float ms = maxScroll();
  float ty = bounds_.y + (ms > 0 ? (viewH - th) * (scroll_ / ms) : 0);
  return {bounds_.r() - 7, ty + 2, 5, std::max(0.f, th - 4)};
}

Widget* ScrollView::hitTest(Point p) {
  if (!visible() || !bounds_.contains(p)) return nullptr;
  if (maxScroll() > 0 && p.x >= bounds_.r() - 10) return this;
  if (Widget* h = content_->hitTest(p)) return h;
  return this;
}

void ScrollView::paintAll(Canvas& c) {
  if (!visible()) return;
  if (std::abs(target_ - scroll_) > 0.3f) {
    double now = nowSeconds();
    float dt = lastTick_ > 0 ? static_cast<float>(std::min(0.05, now - lastTick_)) : 1.f / 60.f;
    lastTick_ = now;
    scroll_ += (target_ - scroll_) * std::min(1.f, dt * 16.f);
    layout();
    animate();
  } else if (scroll_ != target_) {
    scroll_ = target_;
    layout();
    lastTick_ = 0;
  } else {
    lastTick_ = 0;
  }
  c.pushClip(bounds_);
  content_->paintAll(c);
  c.popClip();
  if (maxScroll() > 0) {
    Rect t = thumb();
    c.fillRound(t, 2.5f, Color::rgb(0xffffff, dragging_ ? 0.34f : 0.17f));
  }
}

bool ScrollView::onWheel(const MouseEvent& e) {
  if (e.horizontal || e.ctrl || maxScroll() <= 0) return false;
  target_ = clampf(target_ - e.wheel * 64.f, 0, maxScroll());
  invalidate();
  return true;
}

bool ScrollView::onMouseDown(const MouseEvent& e) {
  if (e.button != 0 || maxScroll() <= 0 || e.pos.x < bounds_.r() - 10) return false;
  Rect t = thumb();
  if (e.pos.y >= t.y && e.pos.y < t.b()) {
    dragging_ = true;
    dragY_ = e.pos.y;
    dragScroll_ = scroll_;
  } else {
    float page = (bounds_.h - pad.t - pad.b) * 0.9f;
    scrollTo(target_ + (e.pos.y < t.y ? -page : page), true);
  }
  return true;
}

void ScrollView::onMouseMove(const MouseEvent& e) {
  if (!dragging_) return;
  float range = bounds_.h - (thumb().h + 4);
  if (range <= 0) return;
  scrollTo(dragScroll_ + (e.pos.y - dragY_) * maxScroll() / range);
}

void ScrollView::onMouseUp(const MouseEvent&) {
  dragging_ = false;
  invalidate();
}

}  // namespace ui
