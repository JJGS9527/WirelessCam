#include "app/Panel.h"
#include "ui/Window.h"

namespace app {

using namespace ui;

Panel::Panel(int number, std::wstring title) {
  auto header = std::make_unique<Box>(Box::Dir::Row, 6.f, Insets{9, 0, 9, 0});
  constexpr Icon symbols[] = {Icon::None, Icon::Media, Icon::Viewer, Icon::Prompt, Icon::Inspector,
                              Icon::Timeline, Icon::Mixer, Icon::Delivery};
  constexpr int panelOrder[] = {0, 3, 2, 1, 4, 0, 0, 4};
  int id = std::clamp(number, 0, 7);
  header->add<PanelIcon>(symbols[id], panelOrder[id]);
  title_ = header->add<Label>(std::move(title), Font{12, 600}, theme::text);
  title_->lp.shrink = 1;
  title_->lp.minSize = 28;
  header_ = static_cast<Box*>(addChild(std::move(header)));
  clip = true;
  cached = true;  // repainted only when something inside changes
}

void Panel::layout() {
  const Rect& b = bounds();
  header_->setBounds({b.x, b.y, b.w, kHeaderHeight});
  if (body_) body_->setBounds({b.x, b.y + kHeaderHeight + 1, b.w, std::max(0.f, b.h - kHeaderHeight - 1)});
}

void Panel::paint(Canvas& c) {
  c.fillRect(bounds(), theme::panel);
  c.fillRect({bounds().x, bounds().y, bounds().w, kHeaderHeight}, theme::header);
  c.hline(bounds().x, bounds().r(), bounds().y + kHeaderHeight, theme::bg);
}

void Panel::paintOver(Canvas& c) { c.hline(bounds().x, bounds().r(), bounds().y, Color::rgb(0xffffff, .035f)); }

void PanelIcon::paint(Canvas& c) {
  if (order_ && window()->inPanel()) {
    c.fillRound(bounds(), 3, Color::rgb(0x464648));
    c.text(std::to_wstring(order_), bounds(), Font{11, 600}, theme::text, Align::Center);
    return;
  }
  c.icon(icon_, bounds(), theme::dim);
}

void SectionTitle::paint(Canvas& c) {
  Rect r = bounds();
  Rect t{r.x, r.y + 10, r.w, r.h - 14};  // 10 px above, 4 px below, like the mockup's margins
  Size s = Graphics::get().measure(text_, theme::fontSmall);
  c.text(text_, t, theme::fontSmall, theme::dim);
  c.hline(t.x + s.w + 6, r.r(), t.cy(), theme::line);
}

void Bar::paint(Canvas& c) {
  Box::paint(c);
  c.fillRect(bounds(), theme::header);
  c.hline(bounds().x, bounds().r(), bounds().y, theme::bg);
}

}  // namespace app
