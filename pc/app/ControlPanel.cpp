#include "app/ControlPanel.h"
#include "ui/Window.h"

#include <algorithm>
#include <cmath>

namespace app {

using namespace ui;

namespace {

struct BeautyPreset {
  const wchar_t* name;
  int smooth, bright, rosy;
};
constexpr BeautyPreset kLooks[] = {
    {L"原画", 0, 0, 0}, {L"自然", 38, 20, 12}, {L"清透", 46, 44, 16}, {L"暖肤", 32, 24, 43}};

constexpr const char* kBeautyKeys[] = {
    "beautySmooth", "beautyBright", "beautyRosy", "beautySlim", "beautyEyes", "beautyNose", "beautyChin"};
constexpr const wchar_t* kBeautyNames[] = {L"磨皮", L"提亮", L"红润", L"瘦脸", L"大眼", L"瘦鼻", L"下巴"};

const Caps& shownCaps(const Model& m) {
  static const Caps sample = Caps::sample();  // shown (disabled) until a phone has told its own
  return m.caps.valid ? m.caps : sample;
}

double logPos(double v, double lo, double hi) {
  if (hi <= lo || v <= 0) return 0;
  return std::clamp(std::log(v / lo) / std::log(hi / lo), 0.0, 1.0);
}
double logVal(double p, double lo, double hi) { return lo * std::pow(hi / lo, std::clamp(p, 0.0, 1.0)); }

std::wstring resolutionLabel(int w, int h) {
  if (w == 1280 && h == 720) return L"1280×720（720p）";
  if (w == 1920 && h == 1080) return L"1920×1080（1080p）";
  if (w == 3840 && h == 2160) return L"3840×2160（4K）";
  return fmt(L"%d×%d", w, h);
}

std::wstring codecLabel(const std::string& c) {
  if (c == "h264") return L"H.264（兼容性好）";
  if (c == "hevc") return L"H.265（文件更小）";
  return widen(c);
}

std::wstring photoLabel(int w, int h) {
  long long wan = std::llround(static_cast<double>(w) * h / 1e6) * 100;  // 万像素
  bool wide = h > 0 && std::abs(static_cast<double>(w) / h - 16.0 / 9.0) < 0.02;
  return fmt(L"%d×%d（%s%lld 万像素）", w, h, wide ? L"16:9，" : L"", wan);
}

std::wstring wbLabel(const std::string& v) {
  if (v == "auto") return L"自动";
  if (v == "daylight") return L"日光";
  if (v == "cloudy") return L"阴天";
  if (v == "shade") return L"阴影";
  if (v == "twilight") return L"黄昏";
  if (v == "incandescent") return L"白炽灯";
  if (v == "fluorescent") return L"荧光灯";
  if (v == "warm-fluorescent") return L"暖色荧光灯";
  if (v == "manual") return L"手动（色温）";
  return widen(v);
}

// Manual focus: the slider runs from the closest distance to 10 m on a log scale; its last
// 2 % mean infinity. Values are diopters (1 / metres), 0 = infinity.
double diopterFromSlider(double v, double minFocusDiopters) {
  if (v >= 0.98) return 0;
  double nearM = 1.0 / std::max(0.1, minFocusDiopters);
  return 1.0 / logVal(v / 0.98, nearM, 10.0);
}
double sliderFromDiopter(double d, double minFocusDiopters) {
  if (d <= 0.1) return 1.0;
  double nearM = 1.0 / std::max(0.1, minFocusDiopters);
  return 0.98 * logPos(1.0 / d, nearM, 10.0);
}
std::wstring distanceText(double d) {
  if (d <= 0.1) return L"无穷远";
  double m = 1.0 / d;
  return m < 1.0 ? fmt(L"%.0f 厘米", m * 100) : fmt(L"%.1f 米", m);
}

int niceIso(double iso) {
  double step = iso < 100 ? 5 : iso < 1000 ? 10 : 100;
  return static_cast<int>(std::round(iso / step) * step);
}

std::wstring shutterText(int64_t ns) {
  if (ns <= 0) return L"";
  if (ns >= 500'000'000) return fmt(L"%.1f 秒", static_cast<double>(ns) / 1e9);
  return fmt(L"1/%.0f", std::round(1e9 / static_cast<double>(ns)));
}

std::wstring evText(int index, double step) {
  double ev = index * step;
  if (std::abs(ev) < 0.01) return L"0 EV";
  return fmt(L"%+.1f EV", ev);
}

Label* keyLabel(Box* row, const wchar_t* text) {
  auto* l = row->add<Label>(text, theme::fontSmall, theme::dim);
  l->lp.fixed = 56;
  return l;
}

Label* valueLabel(Box* row) {
  auto* l = row->add<Label>(L"", theme::fontSmall, theme::text);
  l->align = Align::End;
  l->lp.fixed = 54;
  return l;
}

std::unique_ptr<Box> row() {
  auto r = std::make_unique<Box>(Box::Dir::Row, 8.f);
  r->lp.fixed = 24;
  return r;
}

template <class T>
int indexOf(const std::vector<T>& v, const T& x) {
  auto it = std::find(v.begin(), v.end(), x);
  return it == v.end() ? -1 : static_cast<int>(it - v.begin());
}

}  // namespace

// "● 荣耀 V30 已连接" with battery, temperature, free space and latency, and a disconnect button.
class StatusCard : public Widget {
 public:
  StatusCard(Model& m, std::function<void()> onDisconnect) : model_(m) {
    button_ = add<Button>(L"断开", std::move(onDisconnect));
    button_->padX = 10;
    button_->tooltip = L"断开和手机的连接";
  }
  Size measure(float w) override { return {w, 52}; }
  void layout() override {
    Rect r = bounds();
    Size s = button_->measure(0);
    button_->setBounds({r.r() - s.w - 8, r.y + 6, s.w, 22});
  }
  void sync() {
    button_->setVisible(model_.connected());
    const auto& st = model_.status;
    tooltip.clear();
    if (model_.connected() && model_.settings.mode == "video" && st.hasSize() && st.frameInputWidth > 0) {
      tooltip = fmt(L"相机输入 %d×%d", st.frameInputWidth, st.frameInputHeight);
      if (st.sampleWidth > 0) tooltip += fmt(L" · 取景 %d×%d", st.sampleWidth, st.sampleHeight);
      tooltip += fmt(L" · 成片 %d×%d", st.recordWidth, st.recordHeight);
      if (st.imageWidth > 0 && (st.imageWidth != st.recordWidth || st.imageHeight != st.recordHeight))
        tooltip += fmt(L"（画面 %d×%d）", st.imageWidth, st.imageHeight);
    }
    invalidate();
  }
  void paint(Canvas& c) override {
    Rect r = bounds();
    std::wstring title, detail;
    Color fill, border, accent;
    if (model_.connected()) {
      fill = Color::rgb(0x1d2a22);
      border = Color::rgb(0x2c4a35);
      accent = Color::rgb(0x7ee28f);
      title = model_.deviceName() + L" 已连接";
      const auto& st = model_.status;
      if (model_.settings.mode == "video" && st.hasSize()) {
        auto actual = fmt(L"成片 %d×%d", st.recordWidth, st.recordHeight);
        auto full = title + L" · " + actual;
        title = Graphics::get().measure(full, theme::fontBold).w < button_->bounds().x - r.x - 30
                    ? full : L"已连接 · " + actual;
      }
      const DeviceInfo& d = model_.device;
      std::vector<std::wstring> parts;
      if (d.battery >= 0) parts.push_back(fmt(L"电量 %d%%%s", d.battery, d.charging ? L"（充电中）" : L""));
      if (d.tempC > 0) parts.push_back(fmt(L"%.0f°C", d.tempC));
      if (d.freeBytes >= 0) parts.push_back(L"剩余 " + sizeText(d.freeBytes));
      if (model_.rttMs >= 0) parts.push_back(fmt(L"延迟 %.0f 毫秒", std::max(1.0, model_.rttMs)));
      for (size_t i = 0; i < parts.size(); ++i) detail += (i ? L" · " : L"") + parts[i];
      if (d.thermal >= 3) {
        detail = L"手机过热，请让它休息一下 · " + detail;
      } else if (d.battery >= 0 && d.battery <= 15 && !d.charging) {
        detail = L"电量低，请接上充电器 · " + detail;
      }
    } else {
      fill = Color::rgb(0x26282d);
      border = theme::line;
      accent = model_.conn == ConnState::Connecting ? theme::warn : Color::rgb(0x9aa0aa);
      switch (model_.conn) {
        case ConnState::Connecting:
          title = L"正在连接手机…";
          detail = widen(model_.connIp);
          break;
        case ConnState::Idle:
          title = L"已断开";
          detail = model_.connMessage.empty() ? std::wstring(L"可以在“投屏”画面里重新连接") : model_.connMessage;
          break;
        default:
          title = model_.offline ? L"离线剪辑" : L"未连接手机";
          detail = model_.offline ? L"手机连接和麦克风已停用" : L"正在查找同一 Wi‑Fi 里的手机…";
          break;
      }
    }
    if (model_.connected() && !model_.cameraError.empty()) {
      title = L"已连接 · 相机不可用";
      detail = model_.cameraError;
      accent = theme::warn;
    }
    c.fillRound(r, 5, fill);
    c.strokeRound(r, 5, border);
    c.fillCircle({r.x + 13, r.y + 16}, 3.5f, accent);
    float right = button_->visible() ? button_->bounds().x - 6 : r.r() - 8;
    c.text(title, {r.x + 22, r.y + 6, right - r.x - 22, 20}, theme::fontBold, accent);
    Color detailColor = model_.connected() && (model_.device.thermal >= 3 || (model_.device.battery >= 0 &&
                                                                              model_.device.battery <= 15 &&
                                                                              !model_.device.charging))
                            ? Color::rgb(0xffb86b)
                            : theme::dim;
    c.text(detail, {r.x + 9, r.y + 28, r.w - 18, 16}, theme::fontTiny, detailColor);
  }

 private:
  Model& model_;
  Button* button_;
};

ControlPanel::ControlPanel(Model& model) : Panel(4, L"控制面板"), model_(model) {
  header()->add<Spacer>();
  beautyButton_ = header()->add<Button>(L"美颜", [this] { showBeauty(!beautyBox_->visible()); });
  beautyButton_->padX = 6;
  beautyButton_->tooltip = L"打开或收起视频美颜 · 在手机上同时处理预览和录像";
  mode_ = header()->add<Segmented>(std::vector<std::wstring>{L"录像", L"拍照"}, 0, [this](int i) {
    model_.set("mode", json::quote(i == 0 ? "video" : "photo"));
    changed();
  });

  auto content = std::make_unique<Box>(Box::Dir::Column, 6.f);
  card_ = content->add<StatusCard>(model_, [this] {
    if (onDisconnect) onDisconnect();
  });
  auto settings = std::make_unique<Box>(Box::Dir::Column, 6.f);

  if (model_.demo) {
    auto r = row();
    keyLabel(r.get(), L"演示机型");
    demoPhone_ = r->add<Segmented>(std::vector<std::wstring>{L"安卓", L"iPhone"}, 0, [this](int i) {
      model_.selectDemoPhone(i == 1);
    });
    demoPhone_->lp.flex = 1;
    demoPhone_->tooltip = L"演示机型 · 只切换示例控件，不连接手机或录制文件";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    cameraRow_ = r.get();
    keyLabel(r.get(), L"镜头");
    camera_ = r->add<Segmented>(std::vector<std::wstring>{L"后置", L"前置"}, 0, [this](int i) {
      model_.switchCamera(i == 1);
    });
    camera_->lp.flex = 1;
    camera_->tooltip = L"切换手机前后摄像头，录制时锁定";
    settings->addChild(std::move(r));
  }

  {
    auto r = row();
    frameRow_ = r.get();
    keyLabel(r.get(), L"画幅");
    frameMode_ = r->add<Segmented>(std::vector<std::wstring>{L"自动", L"横 16:9", L"竖 9:16"}, 0,
                                   [this](int i) { chooseFraming(i); });
    frameMode_->lp.flex = 1;
    frameMode_->padX = 5;
    frameMode_->tooltip = L"拍摄画幅 · 自动跟随手机，横屏和竖屏固定成片方向，录像时锁定";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    ratioRow_ = r.get();
    keyLabel(r.get(), L"比例");
    ratios_ = r->add<Segmented>(std::vector<std::wstring>{L"方 1:1", L"横 4:3", L"竖 3:4"}, -1,
                                [this](int i) { chooseFraming(i + 3); });
    ratios_->lp.flex = 1;
    ratios_->padX = 5;
    ratios_->tooltip = L"拍摄比例 · 方形 1:1、横屏 4:3 和竖屏 3:4，预览、录像和照片使用同一构图";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    fitRow_ = r.get();
    keyLabel(r.get(), L"取景");
    frameFit_ = r->add<Segmented>(std::vector<std::wstring>{L"居中裁满", L"完整留边"}, 0, [this](int i) {
      if (!model_.cameraReady() || !model_.caps.canFrameMode || model_.recording()) return;
      model_.set("frameFit", json::quote(i == 1 ? "fit" : "fill"));
      changed();
    });
    frameFit_->lp.flex = 1;
    frameFit_->tooltip = L"画幅取景 · 居中裁满会裁掉两侧或上下，完整留边会保留画面并补黑边";
    settings->addChild(std::move(r));
  }

  if (model_.demo) {
    auto r = row();
    keyLabel(r.get(), L"模拟摆放");
    demoPose_ = r->add<Segmented>(std::vector<std::wstring>{L"手机横放", L"手机竖放"}, 0, [this](int i) {
      if (!model_.cameraReady() || model_.recording()) return;
      model_.set("rotation", i == 1 ? "90" : "-1");
      changed();
    });
    demoPose_->lp.flex = 1;
    demoPose_->tooltip = L"模拟手机摆放 · 可分别体验横放拍竖屏和竖放拍横屏";
    settings->addChild(std::move(r));
  }

  // ---- format (video or photo)
  auto video = std::make_unique<Box>(Box::Dir::Column, 6.f);
  video->add<SectionTitle>(L"录像格式");
  {
    auto r = row();
    keyLabel(r.get(), L"规格上限");
    resolution_ = r->add<ComboBox>(std::vector<std::wstring>{}, 0, [this](int i) {
      if (i < 0 || i >= static_cast<int>(sizes_.size())) return;
      const PhoneSettings& s = model_.settings;
      chooseFormat(sizes_[i].first, sizes_[i].second, s.codec, s.fps, bitrateChoice());
    });
    resolution_->lp.flex = 1;
    resolution_->tooltip = L"这是目标尺寸上限。实际录制尺寸以手机回报的成片尺寸为准";
    video->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"帧率");
    fps_ = r->add<ComboBox>(std::vector<std::wstring>{}, 0, [this](int i) {
      if (i < 0 || i >= static_cast<int>(fpsValues_.size())) return;
      const PhoneSettings& s = model_.settings;
      chooseFormat(s.videoWidth, s.videoHeight, s.codec, fpsValues_[i], bitrateChoice());
    });
    fps_->lp.flex = 1;
    fps_->tooltip = L"60 帧及以上录像时不能拍照";
    video->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"编码");
    codec_ = r->add<ComboBox>(std::vector<std::wstring>{}, 0, [this](int i) {
      if (i < 0 || i >= static_cast<int>(codecValues_.size())) return;
      const PhoneSettings& s = model_.settings;
      chooseFormat(s.videoWidth, s.videoHeight, codecValues_[i], s.fps, bitrateChoice());
    });
    codec_->lp.flex = 1;
    video->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"码率");
    bitrate_ = r->add<ComboBox>(std::vector<std::wstring>{}, 0, [this](int i) {
      const PhoneSettings& s = model_.settings;
      chooseFormat(s.videoWidth, s.videoHeight, s.codec, s.fps, i);
    });
    bitrate_->lp.flex = 1;
    bitrate_->tooltip = L"码率越高画质越好，文件也越大";
    video->addChild(std::move(r));
  }
  videoRows_ = settings->addChild(std::move(video));

  auto photo = std::make_unique<Box>(Box::Dir::Column, 6.f);
  photo->add<SectionTitle>(L"照片格式");
  {
    auto r = row();
    keyLabel(r.get(), L"尺寸");
    photoSize_ = r->add<ComboBox>(std::vector<std::wstring>{}, 0, [this](int i) {
      if (i < 0 || i >= static_cast<int>(photoSizes_.size())) return;
      model_.setMany({{"photoWidth", json::number(photoSizes_[i].first)}, {"photoHeight", json::number(photoSizes_[i].second)}});
      changed();
    });
    photoSize_->lp.flex = 1;
    photo->addChild(std::move(r));
  }
  photoRows_ = settings->addChild(std::move(photo));

  // ---- focus
  settings->add<SectionTitle>(L"对焦");
  {
    auto r = row();
    focusMode_ = r->add<Segmented>(std::vector<std::wstring>{L"连续", L"点击锁定", L"手动"}, 0, [this](int i) {
      if (i == 0) {
        model_.hasFocusPoint = false;
        model_.set("focusMode", json::quote("continuous"));
        model_.resetFocus();
      } else if (i == 1 && shownCaps(model_).tapFocus) {
        model_.set("focusMode", json::quote("auto"));
      } else {
        // Start manual focus where the autofocus is now, so the picture does not jump.
        std::vector<std::pair<std::string, std::string>> v{{"focusMode", json::quote("manual")}};
        if (shownCaps(model_).focusPosition || model_.status.focusDistance > 0) v.emplace_back("focusDistance", json::number(model_.status.focusDistance));
        model_.setMany(v);
      }
      changed();
    });
    focusMode_->tooltip = L"连续：一直自动对焦；点击锁定：在画面上点哪里就对哪里并锁住；手动：用下面的距离";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    focusLabel_ = keyLabel(r.get(), L"距离");
    distance_ = r->add<Slider>(0.f, 1.f, 1.f, [this](float v) {
      const auto& caps = shownCaps(model_);
      double d = caps.focusPosition ? v : diopterFromSlider(v, caps.minFocusDiopters);
      model_.set("focusDistance", json::number(std::round(d * 1000) / 1000));
      distanceText_->setText(caps.focusPosition ? fmt(L"%.0f%%", d * 100) : distanceText(d));
    });
    distance_->lp.flex = 1;
    distanceText_ = valueLabel(r.get());
    distanceRow_ = settings->addChild(std::move(r));
  }

  // ---- exposure
  settings->add<SectionTitle>(L"曝光");
  {
    auto r = row();
    exposureMode_ = r->add<Segmented>(std::vector<std::wstring>{L"自动", L"手动"}, 0, [this](int i) {
      if (i == 0) {
        model_.set("exposureMode", json::quote("auto"));
      } else {
        // Start from the exposure the phone uses now.
        const Caps& caps = shownCaps(model_);
        std::vector<std::pair<std::string, std::string>> v{{"exposureMode", json::quote("manual")}};
        if (model_.status.iso > 0) v.emplace_back("iso", json::number(std::clamp(model_.status.iso, caps.isoMin, caps.isoMax)));
        if (model_.status.exposureNs > 0) {
          v.emplace_back("shutterNs", json::number(std::clamp(model_.status.exposureNs, caps.shutterMinNs, caps.shutterMaxNs)));
        }
        model_.setMany(v);
      }
      changed();
    });
    r->add<Spacer>();
    r->add<Label>(L"锁定", theme::fontSmall, theme::dim);
    aeLock_ = r->add<Toggle>(false, [this](bool on) {
      model_.set("aeLock", json::boolean(on));
      changed();
    });
    aeLock_->tooltip = L"锁定自动曝光，画面亮度不再跟着变";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"补偿");
    ev_ = r->add<Slider>(-4.f, 4.f, 0.f, [this](float v) {
      int index = static_cast<int>(std::lround(v));
      model_.set("evIndex", json::number(index));
      evText_->setText(evText(index, shownCaps(model_).evStep));
    });
    ev_->step = 1;
    ev_->lp.flex = 1;
    evText_ = valueLabel(r.get());
    evRow_ = settings->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"ISO");
    iso_ = r->add<Slider>(0.f, 1.f, 0.5f, [this](float v) {
      const Caps& caps = shownCaps(model_);
      int iso = std::clamp(niceIso(logVal(v, caps.isoMin, caps.isoMax)), caps.isoMin, caps.isoMax);
      model_.set("iso", json::number(iso));
      isoText_->setText(fmt(L"%d", iso));
    });
    iso_->lp.flex = 1;
    isoText_ = valueLabel(r.get());
    isoRow_ = settings->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"快门");
    shutter_ = r->add<Slider>(0.f, 1.f, 0.5f, [this](float v) {
      const Caps& caps = shownCaps(model_);
      auto ns = static_cast<int64_t>(logVal(v, static_cast<double>(caps.shutterMinNs), static_cast<double>(caps.shutterMaxNs)));
      model_.set("shutterNs", json::number(ns));
      shutterText_->setText(shutterText(ns));
    });
    shutter_->lp.flex = 1;
    shutter_->tooltip = L"录像时，快门不会慢过一帧的时间";
    shutterText_ = valueLabel(r.get());
    shutterRow_ = settings->addChild(std::move(r));
  }

  // ---- white balance
  settings->add<SectionTitle>(L"白平衡");
  {
    auto r = row();
    keyLabel(r.get(), L"模式");
    wbMode_ = r->add<ComboBox>(std::vector<std::wstring>{}, 0, [this](int i) {
      if (i < 0 || i >= static_cast<int>(wbValues_.size())) return;
      model_.set("wbMode", json::quote(wbValues_[i]));
      changed();
    });
    wbMode_->lp.flex = 1;
    r->add<Label>(L"锁定", theme::fontSmall, theme::dim);
    awbLock_ = r->add<Toggle>(false, [this](bool on) {
      model_.set("awbLock", json::boolean(on));
      changed();
    });
    awbLock_->tooltip = L"锁定自动白平衡，颜色不再跟着变";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"色温");
    kelvin_ = r->add<Slider>(2500.f, 10000.f, 5000.f, [this](float v) {
      int k = static_cast<int>(std::lround(v / 100) * 100);
      model_.set("wbKelvin", json::number(k));
      kelvinText_->setText(fmt(L"%d K", k));
    });
    kelvin_->step = 100;
    kelvin_->lp.flex = 1;
    kelvin_->tooltip = L"第一次用手动色温时，手机要花大约 2 秒校准";
    kelvin_->trackPainter = [](Canvas& c, const Rect& t) {
      c.fillLinear(t, 2, {t.x, t.y}, {t.r(), t.y},
                   {{0, Color::rgb(0xff9b3d)}, {0.5f, Color::rgb(0xfff3e0)}, {1, Color::rgb(0x9ec9ff)}});
    };
    kelvinText_ = valueLabel(r.get());
    kelvinRow_ = settings->addChild(std::move(r));
  }

  // ---- other
  settings->add<SectionTitle>(L"其他");
  {
    auto r = row();
    keyLabel(r.get(), L"闪光灯");
    flash_ = r->add<ComboBox>(std::vector<std::wstring>{L"关", L"自动", L"开"}, 0, [this](int i) {
      const char* v[] = {"off", "auto", "on"};
      model_.set("photoFlash", json::quote(v[std::clamp(i, 0, 2)]));
      changed();
    });
    flash_->lp.flex = 1;
    flash_->tooltip = L"拍照时的闪光";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"常亮");
    torch_ = r->add<Toggle>(false, [this](bool on) {
      model_.set("torch", json::boolean(on));
      changed();
    });
    torch_->tooltip = L"闪光灯一直亮着（补光）";
    r->add<Spacer>();
    r->add<Label>(L"防抖", theme::fontSmall, theme::dim);
    stabilization_ = r->add<Toggle>(false, [this](bool on) {
      model_.set("stabilization", json::boolean(on));
      changed();
    });
    stabilization_->tooltip = L"防抖可能裁切画面，可用性取决于当前镜头和拍摄格式";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"翻转");
    flip_ = r->add<ComboBox>(std::vector<std::wstring>{}, 0, [this](int i) {
      if (!shownCaps(model_).canFlip) return;
      const char* v[] = {"none", "horizontal", "vertical"};
      model_.set("flip", json::quote(v[std::clamp(i, 0, 2)]));
      changed();
    });
    flip_->lp.flex = 1;
    flip_->tooltip = L"预览、录出来的视频和照片都一起翻转；录像时不能改";
    settings->addChild(std::move(r));
  }
  {
    auto r = row();
    keyLabel(r.get(), L"方向校正");
    rotation_ = r->add<ComboBox>(std::vector<std::wstring>{L"跟随手机", L"0°", L"顺时针 90°", L"180°", L"逆时针 90°"}, 0,
                                 [this](int i) {
                                   const int v[] = {-1, 0, 90, 180, 270};
                                   model_.set("rotation", json::number(v[std::clamp(i, 0, 4)]));
                                   changed();
                                 });
    rotation_->lp.flex = 1;
    rotation_->tooltip = L"方向校正 · 手机平放或重力感应异常时手动转正画面，切换画幅会恢复自动校正";
    settings->addChild(std::move(r));
  }
  settingsBox_ = content->addChild(std::move(settings));

  // The compact dock has room for a few rows. Swap only the body so the
  // tool and camera mode remain reachable at every scroll position.
  beautyBox_ = content->add<Box>(Box::Dir::Column, 4.f);
  beautyBox_->setVisible(false);
  {
    auto r = row();
    beautyEnabled_ = r->add<Toggle>(false, [this](bool on) {
      if (model_.recording()) return;
      const auto& s = model_.settings;
      if (on && beautyTabs_->selected() == 0 && !s.shapeAdjusted() &&
          s.beautySmooth + s.beautyBright + s.beautyRosy == 0) chooseBeauty(1);
      else {
        model_.set("beautyEnabled", json::boolean(on));
        changed();
      }
    });
    beautyEnabled_->tooltip = L"录制前开启。关闭会保留当前强度，恢复原画传输。";
    beautyHint_ = r->add<Label>(L"", theme::fontSmall, theme::dim);
    beautyHint_->lp.flex = 1;
    r->gap = 5;
    beautyTabs_ = r->add<Segmented>(std::vector<std::wstring>{L"肤质", L"脸型"}, 0, [this](int i) {
      skinBox_->setVisible(i == 0);
      shapeBox_->setVisible(i == 1);
      scroll_->scrollTo(0);
      updateBeauty();
    });
    beautyTabs_->padX = 7;
    beautyTabs_->tooltip = L"肤质调节与脸型微调可以叠加使用";
    beautyBox_->addChild(std::move(r));
  }
  skinBox_ = beautyBox_->add<Box>(Box::Dir::Column, 4.f);
  shapeBox_ = beautyBox_->add<Box>(Box::Dir::Column, 4.f);
  shapeBox_->setVisible(false);
  {
    auto r = row();
    r->gap = 4;
    for (int i = 0; i < 4; ++i) {
      auto* button = r->add<Button>(kLooks[i].name, [this, i] { chooseBeauty(i); });
      button->padX = 3;
      button->lp.flex = 1;
      beautyPresets_[i] = button;
    }
    beautyPresets_[0]->tooltip = L"肤质和脸型全部归零，录制中也可对比原画";
    skinBox_->addChild(std::move(r));
  }
  {
    auto r = row();
    shapeStatus_ = r->add<Label>(L"", theme::fontSmall, theme::dim);
    shapeStatus_->lp.flex = 1;
    resetShape_ = r->add<Button>(L"脸型归零", [this] {
      if (!model_.caps.canFaceShape) return;
      model_.setMany({{"beautySlim", "0"}, {"beautyEyes", "0"}, {"beautyNose", "0"}, {"beautyChin", "0"}});
      changed();
    });
    resetShape_->padX = 5;
    resetShape_->tooltip = L"仅重置脸型，保留磨皮、提亮和红润";
    shapeBox_->addChild(std::move(r));
  }
  for (int i = 0; i < 7; ++i) {
    auto r = row();
    keyLabel(r.get(), kBeautyNames[i])->lp.fixed = 36;
    auto* slider = r->add<Slider>(i == 6 ? -100.f : 0.f, 100.f, 0.f, [this, i](float v) {
      model_.set(kBeautyKeys[i], json::number(static_cast<int>(std::lround(v))));
      updateBeauty();
    });
    slider->step = 1;
    slider->lp.flex = 1;
    if (i == 6) {
      slider->tooltip = L"向左缩短下巴，向右拉长，中心为原始长度";
      slider->trackPainter = [slider](Canvas& c, const Rect& t) {
        float x = t.x + t.w * slider->fraction();
        float mid = t.x + t.w * .5f;
        c.fillRound(t, 1.5f, theme::press);
        c.fillRound({mid - .5f, t.y - 2, 1, t.h + 4}, .5f, theme::dim);
        if (x != mid) c.fillRound({std::min(x, mid), t.y, std::abs(x - mid), t.h}, 1.5f,
                                  slider->pressed() ? theme::accent : Color::rgb(0x919397));
      };
    }
    beautySliders_[i] = slider;
    auto* value = r->add<Button>(L"0", [this, i] {
      model_.set(kBeautyKeys[i], "0");
      updateBeauty();
    });
    value->flat = true;
    value->padX = 0;
    value->lp.fixed = 32;
    value->tooltip = std::wstring(L"点击将") + kBeautyNames[i] + L"单独归零";
    beautyValues_[i] = value;
    (i < 3 ? skinBox_ : shapeBox_)->addChild(std::move(r));
  }
  auto* tip = shapeBox_->add<Label>(L"← 缩短　拉长 →　·　点数字归零", theme::fontSmall, theme::dim);
  tip->lp.fixed = 21;
  tip->wrap = false;
  auto scroll = std::make_unique<ScrollView>(std::move(content));
  scroll->pad = Insets{10, 8, 10, 12};
  scroll_ = setBody(std::move(scroll));
  syncFromModel();
  statusChanged();
}

void ControlPanel::showBeauty(bool show) {
  beautyButton_->setOn(show);
  beautyBox_->setVisible(show);
  card_->setVisible(!show);
  settingsBox_->setVisible(!show);
  scroll_->scrollTo(0);
  updateBeauty();
}

void ControlPanel::chooseBeauty(int preset) {
  const auto& s = model_.settings;
  if (!model_.cameraReady() || !model_.caps.canBeauty || !s.beautyAvailable() ||
      (!s.beautyEnabled && model_.recording())) return;
  const auto& p = kLooks[preset];
  std::vector<std::pair<std::string, std::string>> changes{
      {"beautySmooth", json::number(p.smooth)}, {"beautyBright", json::number(p.bright)},
      {"beautyRosy", json::number(p.rosy)}};
  if (preset == 0 && model_.caps.canFaceShape) {
    for (int i = 3; i < 7; ++i) changes.emplace_back(kBeautyKeys[i], "0");
  }
  if (!s.beautyEnabled && preset != 0) changes.emplace_back("beautyEnabled", json::boolean(true));
  model_.setMany(changes);
  changed();
}

void ControlPanel::updateBeauty() {
  const auto& s = model_.settings;
  const bool available = model_.cameraReady() && model_.caps.canBeauty && s.beautyAvailable();
  const bool enabled = available && s.beautyEnabled;
  const bool recording = model_.recording();
  beautyEnabled_->setOn(enabled);
  beautyEnabled_->setEnabled(available && !recording);
  beautyButton_->textColor = enabled ? theme::accent : theme::text;
  const bool shape = enabled && model_.caps.canFaceShape;
  const bool adjusted = s.shapeAdjusted();
  const wchar_t* hint = !model_.connected() ? L"请连接手机" :
      !model_.caps.canBeauty ? L"请升级手机端" :
      !model_.cameraReady() ? L"相机启动中" :
      s.mode != "video" ? L"仅录像可用" :
      !s.beautyAvailable() ? L"高速已暂停" :
      !enabled && recording ? L"录前开启" :
      model_.demo ? L"演示模式" :
      !enabled ? L"开启美颜" :
      recording ? L"录制中" : L"预览与录像";
  beautyHint_->setText(hint);
  beautyHint_->tooltip = !model_.caps.canBeauty ? L"手机端 0.2.3 支持肤质，0.2.4 增加脸型调节" :
      !s.beautyAvailable() ? L"请切到 30 或 60 帧录像，照片与高速录像保留原画" :
      model_.demo ? L"仅演示参数，连接手机后处理真实画面" : L"美颜同时作用于手机录像和电脑预览";
  const auto& face = model_.status.faceStatus;
  const bool tracking = shape && adjusted && face == "tracking" && !model_.demo;
  const wchar_t* state = !model_.connected() ? L"等待连接" :
      !model_.caps.canFaceShape ? L"需要手机端 0.2.4" :
      !available ? hint : !enabled ? L"请先开启美颜" :
      model_.demo ? L"仅演示参数" : !adjusted ? L"调节后跟踪人脸" :
      face == "unavailable" ? L"跟踪不可用" : tracking ? L"正在跟踪人脸" : L"未检测到人脸";
  shapeStatus_->color = tracking ? theme::accent : theme::dim;
  shapeStatus_->setText(state);
  shapeStatus_->tooltip = tracking ? fmt(L"手机本地跟踪一张人脸，最近一次定位耗时 %d 毫秒", model_.status.faceInferenceMs) :
      L"调节任一项后，请让正脸进入画面。失去跟踪时自动停用脸型效果。";
  resetShape_->setEnabled(shape && adjusted);
  for (int i = 0; i < 4; ++i) {
    const auto& p = kLooks[i];
    const bool match = p.smooth == s.beautySmooth && p.bright == s.beautyBright && p.rosy == s.beautyRosy;
    beautyPresets_[i]->setOn(enabled ? match && (i != 0 || !adjusted) : i == 0);
    beautyPresets_[i]->setEnabled(enabled || (available && !recording && i != 0));
  }
  const int values[] = {s.beautySmooth, s.beautyBright, s.beautyRosy, s.beautySlim, s.beautyEyes, s.beautyNose, s.beautyChin};
  for (int i = 0; i < 7; ++i) {
    const bool editable = i < 3 ? enabled : shape;
    beautySliders_[i]->setEnabled(editable);
    if (!beautySliders_[i]->pressed()) beautySliders_[i]->setValue(static_cast<float>(values[i]));
    beautyValues_[i]->setEnabled(editable);
    beautyValues_[i]->setText(i == 6 && values[i] > 0 ? fmt(L"+%d", values[i]) : std::to_wstring(values[i]));
  }
}

int ControlPanel::bitrateChoice() const {
  const PhoneSettings& s = model_.settings;
  if (s.bitrate <= 0) return 0;
  return s.bitrate > s.autoBitrate() ? 1 : 2;
}

// Sends a new video format. Codec and frame rate fall back to what the phone offers for the
// resolution; "higher/lower" bitrates are relative to the automatic value of the new format.
void ControlPanel::chooseFormat(int width, int height, const std::string& codec, int fps, int choice) {
  const Caps& caps = shownCaps(model_);
  std::vector<std::string> codecs = caps.codecs(width, height);
  if (codecs.empty()) return;
  std::string c = indexOf(codecs, codec) >= 0 ? codec : codecs.front();
  std::vector<int> rates = caps.fps(width, height, c);
  if (rates.empty()) return;
  int f = rates.front();
  for (int r : rates) {
    if (std::abs(r - fps) < std::abs(f - fps)) f = r;
  }
  PhoneSettings next = model_.settings;
  next.videoWidth = width;
  next.videoHeight = height;
  next.codec = c;
  next.fps = f;
  next.bitrate = 0;
  int bitrate = choice == 1 ? static_cast<int>(next.autoBitrate() * 1.5) : choice == 2 ? static_cast<int>(next.autoBitrate() * 0.6) : 0;
  model_.setMany({{"videoWidth", json::number(width)},
                  {"videoHeight", json::number(height)},
                  {"codec", json::quote(c)},
                  {"fps", json::number(f)},
                  {"bitrate", json::number(bitrate)}});
  syncFromModel();
  if (onSettingsChanged) onSettingsChanged();
}

void ControlPanel::layout() {
  // A 612 x 860 Codex pane shows only two rows below the status card.
  // Keep all five presets on one line whenever vertical space is limited.
  bool compact = bounds().h < 265 && bounds().w >= 302;
  if (compact != compactFrame_) {
    compactFrame_ = compact;
    syncFraming();
  }
  Panel::layout();
}

void ControlPanel::syncFraming() {
  const auto& caps = shownCaps(model_);
  const auto& s = model_.settings;
  const int extra = s.frameRatio == "1:1" ? 0 : s.frameRatio == "4:3" ? 1 : s.frameRatio == "3:4" ? 2 : -1;
  const int primary = extra >= 0 ? -1 : s.frameMode == "portrait" ? 2 : s.frameMode == "landscape" ? 1 : 0;
  frameMode_->padX = compactFrame_ ? 2.f : 5.f;
  if (caps.frameRatios.empty()) frameMode_->setItems({L"自动", L"横屏", L"竖屏"}, primary);
  else if (compactFrame_)
    frameMode_->setItems({L"自动", L"16:9", L"9:16", L"1:1", L"4:3", L"3:4"}, extra < 0 ? primary : extra + 3);
  else frameMode_->setItems({L"自动", L"横 16:9", L"竖 9:16"}, primary);
  ratioRow_->setVisible(caps.canFrameMode && !caps.frameRatios.empty() && !compactFrame_);
  ratios_->setSelected(extra);
  frameFit_->setSelected(s.frameFit == "fit" ? 1 : 0);
}

void ControlPanel::chooseFraming(int index) {
  if (!model_.cameraReady() || !model_.caps.canFrameMode || model_.recording()) return;
  static constexpr const char* ratios[] = {"native", "16:9", "9:16", "1:1", "4:3", "3:4"};
  if (index < 0 || index > 5) return;
  const auto& supported = model_.caps.frameRatios;
  if (index != 0 && !supported.empty() && std::find(supported.begin(), supported.end(), ratios[index]) == supported.end()) {
    syncFromModel();
    if (window()) window()->toast(L"当前手机或镜头不支持这个比例");
    return;
  }
  const char* mode = index == 0 ? "auto" : (index == 2 || index == 5) ? "portrait" : "landscape";
  std::vector<std::pair<std::string, std::string>> patch{
      {"frameMode", json::quote(mode)}, {"rotation", model_.demo ? json::number(model_.settings.rotation) : "-1"}};
  if (!supported.empty()) patch.emplace_back("frameRatio", json::quote(ratios[index]));
  model_.setMany(patch);
  changed();
}

void ControlPanel::changed() {
  card_->sync();
  syncFromModel();
  if (onSettingsChanged) onSettingsChanged();
}

void ControlPanel::syncFromModel() {
  const Caps& caps = shownCaps(model_);
  const PhoneSettings& s = model_.settings;
  mode_->setSelected(s.mode == "photo" ? 1 : 0);
  videoRows_->setVisible(s.mode != "photo");
  photoRows_->setVisible(s.mode == "photo");

  // Format lists.
  sizes_ = caps.videoSizes();
  std::vector<std::wstring> items;
  for (const auto& [w, h] : sizes_) items.push_back(resolutionLabel(w, h));
  resolution_->setItems(items, indexOf(sizes_, std::pair<int, int>{s.videoWidth, s.videoHeight}));

  codecValues_ = caps.codecs(s.videoWidth, s.videoHeight);
  items.clear();
  for (const auto& c : codecValues_) items.push_back(codecLabel(c));
  codec_->setItems(items, indexOf(codecValues_, s.codec));

  fpsValues_ = caps.fps(s.videoWidth, s.videoHeight, s.codec);
  items.clear();
  for (int f : fpsValues_) items.push_back(fmt(L"%d 帧", f));
  fps_->setItems(items, indexOf(fpsValues_, s.fps));

  PhoneSettings automatic = s;
  automatic.bitrate = 0;
  int a = automatic.autoBitrate();
  bitrate_->setItems({fmt(L"自动（%.0f Mbit/s）", a / 1e6), fmt(L"更高（%.0f Mbit/s）", a * 1.5 / 1e6),
                      fmt(L"更低（%.0f Mbit/s）", a * 0.6 / 1e6)},
                     bitrateChoice());

  photoSizes_ = caps.photoSizes;
  items.clear();
  for (const auto& [w, h] : photoSizes_) items.push_back(photoLabel(w, h));
  photoSize_->setItems(items, indexOf(photoSizes_, std::pair<int, int>{s.photoWidth, s.photoHeight}));

  // Focus, exposure, white balance: sliders that are being dragged keep their position.
  const bool controlled = caps.manualFocus || caps.tapFocus;
  std::vector<std::wstring> focusItems{controlled ? L"连续" : L"手机控制"};
  if (caps.tapFocus) focusItems.push_back(L"点击锁定");
  if (caps.manualFocus) focusItems.push_back(L"手动");
  int focus = caps.manualFocus && s.focusMode == "manual" ? static_cast<int>(focusItems.size()) - 1 :
              caps.tapFocus && s.focusMode == "auto" ? 1 : 0;
  focusMode_->setItems(std::move(focusItems), focus);
  focusMode_->tooltip = !controlled ? L"镜头不支持点击或手动对焦" : caps.focusPosition ? L"镜头位置为相对值，向左调近，向右调远" :
                                             L"连续自动对焦、点击锁定或手动调节对焦距离";
  focusLabel_->setText(caps.focusPosition ? L"镜头位置" : L"距离");
  double d = s.focusMode == "manual" ? s.focusDistance : model_.status.focusDistance;
  if (!distance_->pressed()) {
    distance_->setValue(static_cast<float>(caps.focusPosition ? d : sliderFromDiopter(d, caps.minFocusDiopters)));
    distanceText_->setText(caps.focusPosition ? fmt(L"%.0f%%", d * 100) : distanceText(d));
  }

  if (caps.manualExposure) exposureMode_->setItems({L"自动", L"手动"}, s.exposureMode == "manual" ? 1 : 0);
  else exposureMode_->setItems({L"自动"}, 0);
  aeLock_->setOn(s.aeLock);
  ev_->min = static_cast<float>(caps.evMin);
  ev_->max = static_cast<float>(caps.evMax);
  if (!ev_->pressed()) {
    ev_->setValue(static_cast<float>(s.evIndex));
    evText_->setText(evText(s.evIndex, caps.evStep));
  }
  bool manualExposure = s.exposureMode == "manual";
  int iso = manualExposure || model_.status.iso <= 0 ? s.iso : model_.status.iso;
  if (!iso_->pressed()) {
    iso_->setValue(static_cast<float>(logPos(iso, caps.isoMin, caps.isoMax)));
    isoText_->setText(fmt(L"%d", iso));
  }
  int64_t ns = manualExposure || model_.status.exposureNs <= 0 ? s.shutterNs : model_.status.exposureNs;
  if (!shutter_->pressed()) {
    shutter_->setValue(static_cast<float>(logPos(static_cast<double>(ns), static_cast<double>(caps.shutterMinNs),
                                                 static_cast<double>(caps.shutterMaxNs))));
    shutterText_->setText(shutterText(ns));
  }

  wbValues_ = {"auto"};
  for (const auto& p : caps.wbPresets) if (p != "auto" && p != "manual") wbValues_.push_back(p);
  if (caps.manualWB) wbValues_.push_back("manual");
  items.clear();
  for (const auto& v : wbValues_) items.push_back(wbLabel(v));
  wbMode_->setItems(items, std::max(0, indexOf(wbValues_, s.wbMode)));
  awbLock_->setOn(s.awbLock);
  kelvin_->min = static_cast<float>(caps.kelvinMin);
  kelvin_->max = static_cast<float>(caps.kelvinMax);
  if (!kelvin_->pressed()) {
    kelvin_->setValue(static_cast<float>(s.wbKelvin));
    kelvinText_->setText(fmt(L"%d K", s.wbKelvin));
  }

  const std::string flashValues[] = {"off", "auto", "on"};
  int fi = 0;
  for (int i = 0; i < 3; ++i) {
    if (s.photoFlash == flashValues[i]) fi = i;
  }
  if (demoPhone_) demoPhone_->setSelected(caps.focusPosition ? 1 : 0);
  if (demoPose_) demoPose_->setSelected(s.rotation == 90 || s.rotation == 270 ? 1 : 0);
  camera_->setSelected(caps.frontCamera ? 1 : 0);
  syncFraming();
  flash_->setSelected(fi);
  torch_->setOn(s.torch);
  stabilization_->setOn(s.stabilization);
  if (caps.canFlip) {
    flip_->setItems({L"不翻转", L"左右翻转", L"上下翻转"}, s.flip == "horizontal" ? 1 : s.flip == "vertical" ? 2 : 0);
  } else {
    flip_->setItems({L"需要更新手机端"}, 0);
  }
  const int rotations[] = {-1, 0, 90, 180, 270};
  int ri = 0;
  for (int i = 0; i < 5; ++i) {
    if (s.rotation == rotations[i]) ri = i;
  }
  rotation_->setSelected(ri);
  updateEnabled();
}

void ControlPanel::updateEnabled() {
  const Caps& caps = shownCaps(model_);
  const PhoneSettings& s = model_.settings;
  bool on = model_.cameraReady();
  bool recording = model_.recording();
  settingsBox_->setEnabled(on);
  // Mode and video format cannot change while recording.
  mode_->setEnabled(on && !recording);
  for (Widget* w : {static_cast<Widget*>(resolution_), static_cast<Widget*>(fps_), static_cast<Widget*>(codec_),
                    static_cast<Widget*>(bitrate_)}) {
    w->setEnabled(!recording);
  }
  focusMode_->setEnabled(on && (caps.manualFocus || caps.tapFocus));
  distanceRow_->setVisible(caps.manualFocus);
  distanceRow_->setEnabled(caps.manualFocus && s.focusMode == "manual");
  aeLock_->setEnabled(s.exposureMode != "manual");
  evRow_->setEnabled(s.exposureMode != "manual");
  isoRow_->setEnabled(s.exposureMode == "manual");
  shutterRow_->setEnabled(s.exposureMode == "manual");
  awbLock_->setEnabled(s.wbMode == "auto");
  kelvinRow_->setEnabled(s.wbMode == "manual");
  if (demoPhone_) demoPhone_->setEnabled(on && !recording);
  if (demoPose_) demoPose_->setEnabled(on && !recording);
  cameraRow_->setVisible(caps.canSwitchCamera);
  camera_->setEnabled(on && !recording);
  frameRow_->setVisible(caps.canFrameMode);
  ratioRow_->setVisible(caps.canFrameMode && !caps.frameRatios.empty() && !compactFrame_);
  ratios_->setEnabled(on && !recording);
  fitRow_->setVisible(caps.canFrameMode && s.frameMode != "auto");
  frameMode_->setEnabled(on && !recording);
  frameFit_->setEnabled(on && !recording);
  fps_->tooltip = caps.maxVideoPhotoFps > 0 ? fmt(L"超过 %d 帧时请切到拍照模式再拍照", caps.maxVideoPhotoFps)
                                           : L"60 帧及以上录像时不能拍照";
  flash_->setEnabled(caps.hasFlash);
  torch_->setEnabled(caps.hasTorch);
  stabilization_->setEnabled(caps.hasStabilization && !(recording && caps.lockFraming));
  rotation_->setEnabled(!(recording && caps.lockFraming));
  // A different recording pipeline on the phone: not while recording.
  flip_->setEnabled(caps.canFlip && !recording);
  updateBeauty();
}

void ControlPanel::statusChanged() {
  card_->sync();
  updateEnabled();
}

}  // namespace app
