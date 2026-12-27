#include "app/MeterPanel.h"

#include "ui/Window.h"

#include <algorithm>

namespace app {

using namespace ui;

namespace {

const float kScale[] = {0, -6, -12, -24, -36, -60};

}  // namespace

// Two bars (left and right channel) with a peak-hold mark, the scale, the microphone's name and
// the highest recent level as a number.
class MeterView : public Widget {
 public:
  bool playback = false;
  bool source = false;
  void setSource(bool output, bool fromSource) {
    playback = output;
    source = fromSource;
    for (int ch = 0; ch < 2; ++ch) {
      level_[ch] = hold_[ch] = -100;
      holdAt_[ch] = 0;
    }
    clipAt_ = -10;
    last_ = 0;
    invalidate();
  }
  void setLevels(const std::array<float, 4>& v) {
    double now = nowSeconds();
    double dt = last_ > 0 ? std::min(0.2, now - last_) : 0;
    last_ = now;
    for (int ch = 0; ch < 2; ++ch) {
      float p = std::max(-100.f, v[ch]);
      // Fast rise, slow fall, so short syllables stay readable.
      level_[ch] = p >= level_[ch] ? p : std::max(p, level_[ch] - static_cast<float>(26 * dt));
      if (p >= hold_[ch]) {
        hold_[ch] = p;
        holdAt_[ch] = now;
      } else if (now - holdAt_[ch] > 1.5) {
        hold_[ch] = std::max(p, hold_[ch] - static_cast<float>(15 * dt));
      }
      if (p >= -0.5f) clipAt_ = now;
    }
    bool changed = false;
    for (int ch = 0; ch < 2; ++ch) {
      changed = changed || std::abs(level_[ch] - shownLevel_[ch]) > 0.25f || std::abs(hold_[ch] - shownHold_[ch]) > 0.25f;
    }
    bool clipping = now - clipAt_ < 2;
    if (changed || clipping != shownClip_) invalidate();
  }

  void setDevice(std::wstring name, int sampleRate, bool none) {
    name_ = std::move(name);
    rate_ = sampleRate;
    none_ = none;
    if (!none) error_.clear();
    tooltip = none ? L"" : name_;
    invalidate();
  }

  void setError(std::wstring message) {
    error_ = std::move(message);
    invalidate();
  }

  bool acceptsMouse() const override { return !playback && !tooltip.empty(); }

  void paint(Canvas& c) override {
    for (int ch = 0; ch < 2; ++ch) {
      shownLevel_[ch] = level_[ch];
      shownHold_[ch] = hold_[ch];
    }
    shownClip_ = nowSeconds() - clipAt_ < 2;

    Rect b = bounds().inset(8);
    std::wstring head;
    if (playback) {
      head = source ? L"源素材 · L / R" : L"时间线 · L / R";
    } else if (!error_.empty()) {
      head = L"麦克风不可用";
    } else if (none_) {
      head = L"没有找到麦克风";
    } else if (name_.empty()) {
      head = L"正在打开麦克风…";
    } else {
      head = shortMicName(name_);
      if (rate_ > 0) head += fmt(L" · %.0f kHz", rate_ / 1000.0);
    }
    c.text(head, {b.x, b.y, b.w, 16}, theme::fontTiny,
           playback || (error_.empty() && !none_) ? theme::dim : Color::rgb(0xffb86b));

    Rect dbRect{b.x, b.b() - 18, b.w, 18};
    float top = std::max(hold_[0], hold_[1]);
    if (shownClip_) {
      c.text(L"过载", dbRect, theme::fontBold, theme::rec, Align::Center);
    } else if (top <= -60) {
      c.text(L"< -60 dB", dbRect, theme::fontBold, theme::dim, Align::Center);
    } else {
      c.text(fmt(L"%.0f dB", top), dbRect, theme::fontBold, theme::text, Align::Center);
    }
    Rect area{b.x, b.y + 22, b.w, std::max(20.f, b.h - 22 - 24)};
    if (!playback && !error_.empty()) {
      c.textWrapped(error_, {area.x, area.cy() - 30, area.w, 60}, theme::fontTiny, Color::rgb(0xffb86b), Align::Center);
      return;
    }

    // Scale labels on the left, two bars (left and right channel) next to them.
    float scaleW = 22, barW = 16, gap = 6;
    float total = scaleW + gap + barW * 2 + gap;
    float x = area.cx() - total * 0.5f;
    Rect bars{x + scaleW + gap, area.y, barW * 2 + gap, area.h};
    for (float db : kScale) {
      float y = bars.y + 2 + (bars.h - 4) * (1 - meterPosition(db));
      c.text(fmt(L"%.0f", db), {x - 8, y - 7, scaleW + 8, 14}, theme::fontMicro, theme::dim, Align::End);
    }
    paintBar(c, {bars.x, bars.y, barW, bars.h}, level_[0], hold_[0]);
    paintBar(c, {bars.x + barW + gap, bars.y, barW, bars.h}, level_[1], hold_[1]);
  }

 private:
  void paintBar(Canvas& c, const Rect& r, float levelDb, float peakDb) {
    c.fillLinear(r, 3, {r.x, r.b()}, {r.x, r.y},
                 {{0, Color::rgb(0x2fa64a)}, {0.7f, Color::rgb(0x2fa64a)}, {0.84f, Color::rgb(0xd7b23a)},
                  {0.96f, Color::rgb(0xe5484d)}});
    float level = meterPosition(levelDb);
    Rect cover{r.x, r.y, r.w, r.h * (1 - level)};
    c.pushClip(cover);
    c.fillRound(r, 3, Color::rgb(0x15171a));
    c.popClip();
    if (peakDb > -60) {
      float py = r.y + r.h * (1 - meterPosition(peakDb));
      c.fillRect({r.x, py - 1, r.w, 2}, Color::rgb(0xffd27a));
    }
    c.strokeRound(r, 3, theme::line);
  }

  float level_[2] = {-100, -100}, hold_[2] = {-100, -100};
  double holdAt_[2] = {0, 0};
  float shownLevel_[2] = {-100, -100}, shownHold_[2] = {-100, -100};
  bool shownClip_ = false;
  double clipAt_ = -10;
  double last_ = 0;
  std::wstring name_, error_;
  int rate_ = 0;
  bool none_ = false;
};

float meterPosition(float db) {
  if (db >= kScale[0]) return 1.f;
  for (int i = 1; i < 6; ++i) {
    if (db >= kScale[i]) {
      float t = (db - kScale[i]) / (kScale[i - 1] - kScale[i]);
      return (5 - i + t) / 5.f;
    }
  }
  return 0.f;
}

std::wstring shortMicName(const std::wstring& name) {
  // Windows names endpoints "<kind> (<device>)"; the device part says more.
  size_t open = name.find(L" (");
  if (open != std::wstring::npos && name.size() > open + 3 && name.back() == L')') {
    return name.substr(open + 2, name.size() - open - 3);
  }
  return name;
}

MeterPanel::MeterPanel(Model& model) : Panel(6, L"麦克风"), model_(model) {
  header()->add<Spacer>();
  gear_ = header()->add<Button>(Icon::Gear, [this] { openDeviceList(); });
  gear_->flat = true;
  gear_->textColor = theme::dim;
  gear_->iconSize = 14;
  gear_->padX = 4;
  gear_->tooltip = L"选择麦克风";
  view_ = setBody(std::make_unique<MeterView>());
}

void MeterPanel::setLevels(const std::array<float, 4>& dbfs, bool playback, bool source) {
  if (playback != view_->playback || source != view_->source) {
    view_->setSource(playback, source);
    title()->setText(playback ? L"回放电平" : L"麦克风");
    gear_->setVisible(!playback);
  }
  view_->setLevels(dbfs);
}

void MeterPanel::setDevices(const json::Value& ev) {
  devices_.clear();
  for (const auto& d : ev["devices"].items()) devices_.push_back({d["id"].str(), d["name"].wstr(), d["isDefault"].b()});
  selected_ = ev["selected"].str();
  std::wstring active = ev["activeName"].wstr();
  view_->setDevice(active, ev["sampleRate"].i(), ev["activeId"].str().empty());
  gear_->tooltip = active.empty() ? std::wstring(L"选择麦克风") : L"选择麦克风（现在用的是：" + active + L"）";
}

void MeterPanel::setError(const std::wstring& message) { view_->setError(message); }

void MeterPanel::openDeviceList() {
  Window* w = window();
  if (!w) return;
  std::wstring def;
  for (const auto& d : devices_) {
    if (d.isDefault) def = shortMicName(d.name);
  }
  std::vector<std::wstring> items{def.empty() ? std::wstring(L"跟随系统默认") : L"跟随系统默认（" + def + L"）"};
  std::vector<std::string> ids{""};
  int sel = 0;
  for (const auto& d : devices_) {
    if (d.id == selected_) sel = static_cast<int>(items.size());
    items.push_back(d.name);
    ids.push_back(d.id);
  }
  float width = 320;
  float h = static_cast<float>(items.size()) * PopupList::kItemHeight + 2 * PopupList::kPad;
  Rect g = gear_->bounds();
  Size ws = w->clientSize();
  Rect pr{std::max(4.f, g.r() - width), g.b() + 2, width, h};
  if (pr.b() > ws.h - 4) pr.y = std::max(4.f, g.y - 2 - h);
  auto list = std::make_unique<PopupList>(
      items, sel,
      [this, ids](int i) {
        if (i >= 0 && i < static_cast<int>(ids.size()) && onPickDevice) onPickDevice(ids[i]);
      },
      theme::fontSmall);
  list->setBounds(pr);
  w->openPopup(std::move(list));
}

}  // namespace app
