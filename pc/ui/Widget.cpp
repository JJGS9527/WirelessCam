#include "ui/Widget.h"

#include "ui/Window.h"

namespace ui {

Widget::~Widget() {
  if (window_) window_->widgetGone(this);
}

Widget* Widget::addChild(std::unique_ptr<Widget> child) {
  child->parent_ = this;
  child->attach(window_);
  children_.push_back(std::move(child));
  requestLayout();
  return children_.back().get();
}

void Widget::removeChild(Widget* child) {
  for (auto it = children_.begin(); it != children_.end(); ++it) {
    if (it->get() != child) continue;
    std::unique_ptr<Widget> owned = std::move(*it);
    children_.erase(it);
    owned->parent_ = nullptr;
    if (window_) {
      window_->deferDelete(std::move(owned));
    }
    requestLayout();
    return;
  }
}

void Widget::clearChildren() {
  while (!children_.empty()) removeChild(children_.back().get());
}

void Widget::attach(Window* w) {
  if (window_ == w) return;
  if (window_) window_->widgetGone(this);
  window_ = w;
  for (auto& c : children_) c->attach(w);
}

void Widget::setBounds(const Rect& r) {
  bounds_ = r;
  layout();
}

Size Widget::measure(float) { return {bounds_.w, bounds_.h}; }

void Widget::requestLayout() {
  if (window_) window_->requestLayout();
}

void Widget::setVisible(bool v) {
  if (visible_ == v) return;
  visible_ = v;
  if (!v && window_) window_->widgetHidden(this);
  requestLayout();
}

bool Widget::enabled() const {
  for (const Widget* w = this; w; w = w->parent_) {
    if (!w->enabled_) return false;
  }
  return true;
}

void Widget::setEnabled(bool e) {
  if (enabled_ == e) return;
  enabled_ = e;
  if (!e && window_) window_->widgetHidden(this);
  invalidate();
}

bool Widget::focused() const { return window_ && window_->focus() == this; }

void Widget::paintAll(Canvas& c) {
  if (!visible_) return;
  if (cached && cache_ && !c.caching()) {
    float s = cacheScale_;
    D2D1_RECT_F dst{cacheX_ / s, cacheY_ / s, (cacheX_ + static_cast<float>(cacheW_)) / s,
                    (cacheY_ + static_cast<float>(cacheH_)) / s};
    c.dc()->DrawBitmap(cache_.Get(), &dst, 1.f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr, nullptr);
    return;
  }
  // A disabled subtree is drawn faded once, at its top.
  bool fade = !enabled_ && (!parent_ || parent_->enabled());
  if (fade) c.pushLayer(theme::disabledAlpha);
  paint(c);
  if (clip) c.pushClip(bounds_);
  for (auto& child : children_) {
    if (child->visible_ && (child->bounds_.intersects(c.clipRect()) || child->bounds_.empty())) child->paintAll(c);
  }
  if (clip) c.popClip();
  paintOver(c);
  if (fade) c.popLayer();
}

Widget* Widget::hitTest(Point p) {
  if (!visible_ || !bounds_.contains(p)) return nullptr;
  for (auto it = children_.rbegin(); it != children_.rend(); ++it) {
    if (Widget* hit = (*it)->hitTest(p)) return hit;
  }
  return acceptsMouse() ? this : nullptr;
}

void Widget::markDirty() {
  for (Widget* w = this; w; w = w->parent_) w->dirty_ = true;
}

void Widget::invalidate() {
  markDirty();
  if (window_) window_->requestFrame();
}

void Widget::animate() {
  markDirty();
  if (window_) window_->animate();
}

// ---------------------------------------------------------------------------------------------

Align Box::crossOf(const Widget* w) const {
  if (w->lp.cross) return *w->lp.cross;
  return dir == Dir::Row ? Align::Center : Align::Stretch;
}

void Box::layout() {
  const bool row = dir == Dir::Row;
  Rect in = bounds_.inset(pad);
  float mainAvail = row ? in.w : in.h;
  float crossAvail = row ? in.h : in.w;

  std::vector<Widget*> items;
  for (const auto& c : children()) {
    if (c->visible()) items.push_back(c.get());
  }
  if (items.empty()) return;

  std::vector<float> sizes(items.size(), 0.f);
  float used = gap * static_cast<float>(items.size() - 1);
  float flexTotal = 0;
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& p = items[i]->lp;
    if (p.flex > 0) {
      flexTotal += p.flex;
      sizes[i] = p.minSize;
    } else if (p.fixed >= 0) {
      sizes[i] = p.fixed;
    } else {
      Size m = items[i]->measure(row ? 100000.f : in.w);
      sizes[i] = row ? m.w : m.h;
    }
    used += sizes[i];
  }
  if (used > mainAvail) {
    // Too wide: shrink the children that allow it, down to their minimum size.
    float over = used - mainAvail, weight = 0;
    for (size_t i = 0; i < items.size(); ++i) {
      const auto& p = items[i]->lp;
      if (p.shrink > 0 && p.flex <= 0) weight += p.shrink * std::max(0.f, sizes[i] - p.minSize);
    }
    if (weight > 0) {
      for (size_t i = 0; i < items.size(); ++i) {
        const auto& p = items[i]->lp;
        if (p.shrink <= 0 || p.flex > 0) continue;
        float room = std::max(0.f, sizes[i] - p.minSize);
        float cut = std::min(room, over * p.shrink * room / weight);
        sizes[i] -= cut;
        used -= cut;
      }
    }
  }
  float free = std::max(0.f, mainAvail - used);
  if (flexTotal > 0) {
    for (size_t i = 0; i < items.size(); ++i) {
      if (items[i]->lp.flex > 0) sizes[i] += free * items[i]->lp.flex / flexTotal;
    }
    free = 0;
  }

  float pos = row ? in.x : in.y;
  if (justify == Align::Center) pos += free * 0.5f;
  if (justify == Align::End) pos += free;
  for (size_t i = 0; i < items.size(); ++i) {
    Widget* w = items[i];
    Align ca = crossOf(w);
    float cs;
    if (w->lp.crossSize >= 0) {
      cs = w->lp.crossSize;
    } else if (ca == Align::Stretch) {
      cs = crossAvail;
    } else {
      Size m = w->measure(row ? sizes[i] : in.w);
      cs = std::min(row ? m.h : m.w, crossAvail);
    }
    float cstart = row ? in.y : in.x;
    if (ca == Align::Center) cstart += (crossAvail - cs) * 0.5f;
    if (ca == Align::End) cstart += crossAvail - cs;
    w->setBounds(row ? Rect{pos, cstart, sizes[i], cs} : Rect{cstart, pos, cs, sizes[i]});
    pos += sizes[i] + gap;
  }
}

Size Box::measure(float availWidth) {
  const bool row = dir == Dir::Row;
  float innerW = availWidth - pad.l - pad.r;
  float main = 0, cross = 0;
  int n = 0;
  for (const auto& c : children()) {
    if (!c->visible()) continue;
    ++n;
    Size m = c->measure(row ? 100000.f : innerW);
    float ms = c->lp.fixed >= 0 ? c->lp.fixed : (row ? m.w : m.h);
    if (c->lp.flex > 0 && c->lp.fixed < 0) ms = std::max(c->lp.minSize, row ? m.w : m.h);
    float cs = c->lp.crossSize >= 0 ? c->lp.crossSize : (row ? m.h : m.w);
    main += ms;
    cross = std::max(cross, cs);
  }
  if (n > 1) main += gap * static_cast<float>(n - 1);
  return row ? Size{main + pad.l + pad.r, cross + pad.t + pad.b} : Size{cross + pad.l + pad.r, main + pad.t + pad.b};
}

void Box::paint(Canvas& c) {
  if (background.a > 0) {
    if (radius > 0) {
      c.fillRound(bounds_, radius, background);
    } else {
      c.fillRect(bounds_, background);
    }
  }
  if (border.a > 0) c.strokeRound(bounds_, radius, border);
}

}  // namespace ui
