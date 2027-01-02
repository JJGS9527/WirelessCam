#include "app/Workspace.h"

#include "app/Dialogs.h"
#include "app/Editor.h"
#include "app/ScreenPanel.h"
#include "ui/Window.h"

#include <algorithm>
#include <cmath>

namespace app {

using namespace ui;

namespace {
constexpr float kTopBar = 32;
constexpr float kDivider = 4;
constexpr float kGap = 2;
constexpr float kPageWidth = 86;
constexpr float kMinPreview = 480;
float bottomBar(float h) { return h < 800 ? 43.f : 49.f; }
}  // namespace

// The workbench uses the same vector artwork at all DPI settings.
class PageButton final : public Widget {
 public:
  PageButton(Icon icon, std::wstring label, std::function<void()> action, bool page = false)
      : icon_(icon), label_(std::move(label)), action_(std::move(action)), page_(page) {}
  void setLabel(std::wstring value) { label_ = std::move(value); invalidate(); }
  void active(bool value) {
    if (active_ != value) {
      active_ = value;
      invalidate();
    }
  }
  void paint(Canvas& c) override {
    Rect b = bounds();
    bool hover = hovered() && enabled();
    Color fg = active_ || hover ? kWhite : theme::dim;
    if (hover || active_) c.fillRect(b, pressed() ? theme::press : hover ? theme::hover : theme::barActive);
    if (page_) {
      float y = b.cy() - 16;
      c.icon(icon_, {b.cx() - 9, y, 18, 18}, fg);
      if (icon_ == Icon::Viewer) {
        c.fillCircle({b.cx()+8, y+2}, 4.1f, theme::chrome);
        c.fillCircle({b.cx()+8, y+2}, 2.9f, theme::rec);
      }
      c.text(label_, {b.x, y + 19, b.w, 16}, theme::fontTiny, fg, Align::Center);
      if (active_) c.fillRect({b.x, b.b() - 2, b.w, 2}, theme::accent);
    } else {
      float x = label_.empty() ? b.cx() - 8 : b.x + 10;
      c.icon(icon_, {x, b.cy() - 8, 16, 16}, fg);
      if (!label_.empty()) c.text(label_, {x + 21, b.y, b.w - 34, b.h}, theme::fontSmall, fg);
      if (active_) c.fillRect({b.x + 7, b.b() - 2, b.w - 14, 2}, theme::accent);
    }
  }
  bool onMouseDown(const MouseEvent& e) override { return e.button == 0; }
  void onMouseUp(const MouseEvent& e) override {
    if (!e.cancelled && bounds().contains(e.pos) && action_) action_();
  }
  Cursor cursor() const override { return Cursor::Hand; }

 private:
  Icon icon_;
  std::wstring label_;
  std::function<void()> action_;
  bool page_, active_ = false;
};

class Divider final : public Widget {
 public:
  std::function<void(float)> move;
  std::function<void()> reset;
  Cursor cursor() const override { return Cursor::SizeNS; }
  void paint(Canvas& c) override {
    auto b = bounds();
    c.fillRect(b, theme::bg);
    c.fillRect({b.cx() - 22, b.cy() - 1, 44, 2}, hovered() || pressed() ? theme::accent : theme::track);
  }
  bool onMouseDown(const MouseEvent& e) override {
    if (e.button != 0) return false;
    if (e.clicks >= 2) { reset(); return false; }
    y_ = bounds().cy();
    offset_ = y_ - e.pos.y;
    return true;
  }
  void onMouseMove(const MouseEvent& e) override {
    if (pressed()) move(e.pos.y + offset_);
  }
  void onMouseUp(const MouseEvent& e) override {
    move(e.cancelled ? y_ : e.pos.y + offset_);
  }
 private:
  float offset_ = 0, y_ = 0;
};

Workspace::Preset Workspace::defaults(Page page) {
  switch (page) {
    case Page::Media:   return {true, false, false, true, 0.66f};
    case Page::Capture: return {true, true, true, true};
    case Page::Edit:    return {true, false, true, true};
    case Page::Prompt:  return {false, true, false, false, 0.70f};
    case Page::Deliver: return {false, false, true, true, 0.63f};
    case Page::Screen:  return {false, false, false, false};
  }
  return {true, false, true, true};
}

Workspace::Workspace(Model& model, Editor& editor)
    : model_(model), editor_(editor), page_(model.offline ? Page::Edit : Page::Capture) {
  media_ = add<PageButton>(Icon::Media, L"媒体池", [this] { if (page_ == Page::Screen) screen_->media(); else toggle(&Preset::media); });
  prompt_ = add<PageButton>(Icon::Prompt, L"提词器", [this] { toggle(&Preset::prompt); });
  side_ = add<PageButton>(Icon::Inspector, L"检查器", [this] { if (page_ == Page::Screen) screen_->inspector(); else toggle(&Preset::side); });
  meters_ = add<PageButton>(Icon::Mixer, L"音频表", [this] { toggle(&Preset::meters); });
  quick_ = add<PageButton>(Icon::Export, L"快速导出", [this] { if (page_ == Page::Screen) screen_->render(false); else editor_.exportVideo(); });
  quick_->tooltip = L"按当前时间线导出 MP4（Ctrl+E）";
  save_ = add<PageButton>(Icon::Save, L"", [this] { if (page_ == Page::Screen) screen_->save(true); else if (save) save(); });
  save_->tooltip = L"保存时间线和提词稿（Ctrl+S）";
  reset_ = add<PageButton>(Icon::Layout, L"", [this] { resetLayout(); });
  reset_->tooltip = L"恢复当前页面的默认布局";
  help_ = add<PageButton>(Icon::Keyboard, L"", [this] { showShortcuts(*window(), page_ == Page::Screen); });
  help_->tooltip = L"查看快捷键（F1）";
  constexpr Icon icons[] = {Icon::Media, Icon::Camera, Icon::Timeline, Icon::Prompt, Icon::Delivery, Icon::Viewer};
  constexpr const wchar_t* names[] = {L"媒体", L"拍摄", L"剪辑", L"提词", L"交付", L"录屏"};
  constexpr const wchar_t* tips[] = {L"浏览拍摄素材", L"连接手机与录制", L"剪辑时间线", L"提词与排练", L"选择输出范围与导出", L"屏幕录制与运镜曲线"};
  for (int i = 0; i < 6; ++i) {
    auto page = static_cast<Page>(i);
    presets_[i] = defaults(page);
    panelPresets_[i] = panelDefault();
    pages_[i] = add<PageButton>(icons[i], names[i], [this, page] { select(page); }, true);
    pages_[i]->tooltip = fmt(L"%s（Shift+%d）", tips[i], i + 1);
  }
  if (model.offline) pages_[1]->tooltip = L"离线模式无法拍摄，请关闭本窗口后用联机模式启动";
  divider_ = add<Divider>();
  divider_->tooltip = L"上下拖动调整监看区和时间线高度，双击恢复";
  divider_->move = [this](float y) {
    float height = std::max(1.f, bounds().h - kTopBar - bottomBar(bounds().h) - kDivider);
    preset().top = std::clamp((y - bounds().y - kTopBar - kDivider * 0.5f) / height, 0.f, 1.f);
    requestLayout();
  };
  divider_->reset = [this] { preset().top = (inPanel_ ? panelDefault() : defaults(page_)).top; requestLayout(); };
}

void Workspace::setPanels(Widget* files, Widget* preview, Widget* prompt, Widget* side,
                          Widget* timeline, Widget* meters, ScreenPanel* screen) {
  screen_ = screen;
  panels_ = {files, preview, prompt, side, timeline, meters};
  mode_ = model_.previewMode;
  updateDocks();
  sync();
}

Workspace::Preset Workspace::panelDefault() const { return {true, true, true, false, .72f}; }

void Workspace::setPanelLayout(bool value) {
  if (value == inPanel_) return;
  inPanel_ = value;
  media_->setLabel(value ? L"素材库" : L"媒体池");
  side_->setLabel(value ? L"控制" : L"检查器");
  updateDocks();
}

void Workspace::resetLayout() {
  if (page_ == Page::Screen) return screen_->resetLayout();
  preset() = inPanel_ ? panelDefault() : defaults(page_);
  updateDocks();
}

void Workspace::toggle(bool Preset::*dock) {
  auto& p = preset();
  p.*dock = !(p.*dock);
  updateDocks();
}

void Workspace::showPrompt() {
  if (page_ == Page::Screen) select(Page::Prompt);
  if (!preset().prompt) toggle(&Preset::prompt);
}

void Workspace::select(Page page) {
  if (editor_.dragging()) return;
  if (page_ == Page::Screen && page != page_) {
    if (screen_->busy()) return window()->toast(L"请先结束录屏或等待当前操作完成。");
    if (!screen_->save()) return;
  }
  if (page == Page::Screen && (editor_.importing() || editor_.exporting() || editor_.scrubbing()))
    return window()->toast(L"请稍候，时间线正在读取或导出素材。");
  if (model_.offline && page == Page::Capture) return;
  if (model_.recording() && page != Page::Capture && page != Page::Prompt) {
    window()->toast(L"正在录制，停录后可切换到剪辑或交付。");
    return;
  }
  page_ = page;
  if (page == Page::Screen) {
    // Leave the camera, teleprompter and editing mode untouched behind this page.
    mode_ = model_.previewMode;
    updateDocks();
    sync();
    return;
  }
  if (page == Page::Prompt) preset().prompt = true;
  if (page == Page::Deliver) preset().side = true;
  if (page == Page::Media) preset().media = true;
  int next = page == Page::Capture ? 0 : page == Page::Prompt ? model_.previewMode : 1;
  mode_ = next;
  updateDocks();
  if (changeMode) changeMode(next);
}

void Workspace::updateDocks() {
  auto& p = preset();
  bool screen = page_ == Page::Screen;
  screen_->activate(screen, inPanel_);
  for (int i=0; i<6; ++i) {
    bool visible[] = {p.media,true,p.prompt,p.side,true,p.meters};
    panels_[i]->setVisible(!screen && visible[i]);
  }
  divider_->setVisible(!screen);
  prompt_->setVisible(!screen);
  meters_->setVisible(!screen);
  media_->setLabel(screen ? L"媒体池" : inPanel_ ? L"素材库" : L"媒体池");
  side_->setLabel(screen ? L"检查器" : inPanel_ ? L"控制" : L"检查器");
  save_->setLabel(screen ? L"保存" : L"");
  quick_->tooltip = screen ? L"导出运镜效果为新 MP4（Ctrl+E）" : L"按当前时间线导出 MP4（Ctrl+E）";
  save_->tooltip = screen ? L"保存录屏运镜曲线（Ctrl+S）" : L"保存时间线和提词稿（Ctrl+S）";
  media_->active(screen ? false : p.media);
  prompt_->active(p.prompt);
  side_->active(screen ? false : p.side);
  meters_->active(p.meters);
  for (size_t i = 0; i < pages_.size(); ++i) pages_[i]->active(i == static_cast<size_t>(page_));
  requestLayout();
  invalidate();
}

void Workspace::sync() {
  if (page_ != Page::Screen && mode_ != model_.previewMode) {
    mode_ = model_.previewMode;
    page_ = mode_ == 0 ? Page::Capture : Page::Edit;
    updateDocks();
  }
  bool rec = model_.recording();
  bool screen = page_ == Page::Screen;
  bool free = !screen || !screen_->busy();
  for (int i : {0, 2, 4, 5}) pages_[i]->setEnabled(!rec && (free || i == 5));
  pages_[1]->setEnabled(free && !model_.offline);
  pages_[3]->setEnabled(free);
  quick_->setEnabled(screen ? screen_->canExport() : !model_.demo && !model_.takes.empty() && !editor_.exporting() && !rec);
  save_->setEnabled(!model_.demo && free);
  int status = rec ? 3 : editor_.exporting() ? 2 : model_.connected() ? 1 : 0;
  int clips = static_cast<int>(model_.takes.size());
  if (status != status_ || clips != clipCount_) {
    status_ = status;
    clipCount_ = clips;
    invalidate();
  }
}

void Workspace::layout() {
  Rect b = bounds();
  float footer = bottomBar(b.h);
  float high = std::max(1.f, b.h - kTopBar - footer - kDivider);
  float top = std::clamp(std::round(high * preset().top), std::min(310.f, high * 0.55f),
                         std::max(high - 222.f, high * 0.55f));
  float y = b.y + kTopBar;
  float y2 = y + top + kDivider;

  media_->setBounds({b.x + (inPanel_ ? 84 : 5), b.y, 78, kTopBar - 1});
  prompt_->setBounds({b.x + (inPanel_ ? 5 : 84), b.y, 78, kTopBar - 1});
  save_->setBounds({b.x + 171, b.y, 36, kTopBar - 1});
  side_->setBounds({b.r() - 83, b.y, 78, kTopBar - 1});
  meters_->setBounds({b.r() - 162, b.y, 78, kTopBar - 1});
  quick_->setBounds({b.r() - 261, b.y, 90, kTopBar - 1});
  reset_->setBounds({b.r() - 81, b.b() - footer, 38, footer});
  help_->setBounds({b.r() - 43, b.b() - footer, 38, footer});
  // Visual position is independent of the stable shortcuts and panel IDs.
  constexpr int order[] = {0, 1, 5, 2, 3, 4};
  const float pageWidth = std::min(kPageWidth, std::floor((b.w - 206) / 6));
  for (int i = 0; i < 6; ++i)
    pages_[order[i]]->setBounds({b.cx() + (i - 3.f) * pageWidth, b.b() - footer + 1, pageWidth, footer - 1});
  if (page_ == Page::Screen) {
    media_->setBounds({b.x+5,b.y,82,kTopBar-1});
    save_->setBounds({b.x+90,b.y,69,kTopBar-1});
    quick_->setBounds({b.r()-185,b.y,96,kTopBar-1});
    screen_->setBounds({b.x,y,b.w,b.h-kTopBar-footer});
    return;
  }
  if (inPanel_) return layoutPanel(b, top, high);

  // All widths are DIP. At 1280 the capture view still has room for four useful columns.
  const auto& p = preset();
  float left = p.media ? (page_ == Page::Media ? std::clamp(std::floor(b.w * 0.31f), 310.f, 550.f)
                                               : std::clamp(std::floor(b.w * .20f), 250.f, 412.f)) : 0.f;
  float side = p.side ? std::clamp(std::floor(b.w * .20f), 260.f, 410.f) : 0.f;
  float prompt = p.prompt ? (page_ == Page::Prompt ? std::floor(b.w * 0.40f) :
                              std::clamp(std::floor(b.w * .20f), 250.f, 480.f)) : 0.f;
  float gaps = (int(p.media) + int(p.side) + int(p.prompt)) * kGap;
  float excess = left + side + prompt + gaps + kMinPreview - b.w;
  if (excess > 0) {
    auto reduce = [&](float& width, float min) {
      float cut = std::min(excess, std::max(0.f, width - min));
      width -= cut;
      excess -= cut;
    };
    reduce(prompt, 250);
    reduce(left, 248);
    reduce(side, 252);
  }
  float x = b.x;
  if (p.media) {
    panels_[0]->setBounds({x, y, left, top});
    x += left + kGap;
  }
  float width = std::max(1.f, b.w - left - side - prompt - gaps);
  panels_[1]->setBounds({x, y, width, top});
  x += width + kGap;
  if (p.prompt) {
    panels_[2]->setBounds({x, y, prompt, top});
    x += prompt + kGap;
  }
  if (p.side) panels_[3]->setBounds({x, y, side, top});
  divider_->setBounds({b.x, y + top, b.w, kDivider});
  float meterWidth = p.meters ? std::clamp(std::floor(b.w * .10f), 128.f, 202.f) : 0.f;
  float tw = b.w - (p.meters ? meterWidth + kGap : 0);
  panels_[4]->setBounds({b.x, y2, tw, high - top});
  if (p.meters) panels_[5]->setBounds({b.r() - meterWidth, y2, meterWidth, high - top});
}

// The Codex pane has its own presets. The prompter stays on the left and
// the viewer, media and controls stay to its right, even at narrow widths.
void Workspace::layoutPanel(Rect b, float top, float high) {
  const auto& p = preset();
  const float y = b.y + kTopBar;
  const float minPrompt = b.w < 790 ? 232.f : 250.f;
  const float prompt = p.prompt ? std::clamp(std::floor(b.w * (b.w >= 1280 ? .20f : .265f)), minPrompt, 458.f) : 0;
  const float x = b.x + (p.prompt ? prompt + kGap : 0.f);
  const float room = b.r() - x;
  const bool wrap = (p.side || p.media) && room < kMinPreview + (p.side ? 268 : 0) + (p.media ? 268 : 0);
  const bool stacked = p.side && p.media && room < 534;
  if (wrap) top = std::max(top, std::min(high - 220.f, 526.f));
  if (stacked) top = std::max(top, std::min(high - 211.f, 605.f));
  if (p.prompt) panels_[2]->setBounds({b.x, y, prompt, top});
  if (stacked) {
    // Give footage and controls the full width of the right column.
    // Keep one complete thumbnail and both model/lens selectors above the
    // timeline even at the minimum panel size of 612 x 860.
    constexpr float minMedia = 161.f, minControls = 161.f, minMonitor = 228.f;
    float maxMonitor = std::min(top - minMedia - minControls - 2 * kGap, room * .6f + 125.f);
    float monitor = std::clamp(std::round(top * .45f), minMonitor, std::max(minMonitor, maxMonitor));
    float remaining = top - monitor - 2 * kGap;
    float media = std::max(minMedia, std::floor(remaining * .47f));
    panels_[1]->setBounds({x, y, room, monitor});
    panels_[0]->setBounds({x, y + monitor + kGap, room, media});
    panels_[3]->setBounds({x, y + monitor + media + 2 * kGap, room, remaining - media});
  } else if (wrap) {
    float below = std::clamp(std::round(top * .45f), 204.f, std::max(204.f, top - 284.f));
    float monitor = top - below - kGap;
    float mediaW = p.media && p.side ? std::floor((room - kGap) * .5f) : room;
    panels_[1]->setBounds({x, y, room, monitor});
    if (p.media) panels_[0]->setBounds({x, y + monitor + kGap, mediaW, below});
    if (p.side) {
      float left = p.media ? x + mediaW + kGap : x;
      panels_[3]->setBounds({left, y + monitor + kGap, b.r() - left, below});
    }
  } else {
    int n = int(p.media) + int(p.side);
    float column = n ? std::min(std::clamp(std::floor(b.w * .19f), 266.f, 400.f),
                                std::floor((room - kMinPreview) / n) - kGap) : 0;
    float w = room - n * (column + kGap);
    panels_[1]->setBounds({x, y, w, top});
    if (p.media) panels_[0]->setBounds({x + w + kGap, y, column, top});
    if (p.side) panels_[3]->setBounds({b.r() - column, y, column, top});
  }
  divider_->setBounds({b.x, y + top, b.w, kDivider});
  float meter = p.meters ? std::clamp(std::floor(b.w * .11f), 118.f, 192.f) : 0;
  float ty = y + top + kDivider;
  panels_[4]->setBounds({b.x, ty, b.w - (p.meters ? meter + kGap : 0), high - top});
  if (p.meters) panels_[5]->setBounds({b.r() - meter, ty, meter, high - top});
}

void Workspace::paint(Canvas& c) {
  Rect b = bounds();
  float footer = bottomBar(b.h);
  c.fillRect(b, theme::bg);
  Rect top{b.x, b.y, b.w, kTopBar - 1};
  Rect bottom{b.x, b.b() - footer + 1, b.w, footer - 1};
  c.fillRect(top, theme::chrome);
  c.fillRect(bottom, theme::chrome);
  if (page_ == Page::Screen) {
    for (float x : {b.x + 88, b.r() - 87}) c.vline(x,b.y+7,b.y+kTopBar-8,theme::line);
    c.text(b.w < 800 ? L"无线相机    /    录屏" : L"无线相机    /    屏幕录制",top,theme::fontBold,theme::text,Align::Center);
    auto col = screen_->recording() ? theme::rec : screen_->busy() ? theme::warn : theme::ok;
    c.fillCircle({b.x+16,bottom.cy()},3.5f,col);
    c.text(screen_->status(),{b.x+28,bottom.y,70,bottom.h},theme::fontSmall,theme::text);
    c.vline(b.r()-86,bottom.cy()-7,bottom.cy()+7,theme::line);
    if (b.w>900) c.text(L"WirelessCam",{b.r()-230,bottom.y,128,bottom.h},theme::fontSmall,theme::dim,Align::End);
    return;
  }
  for (float x : {b.x + 166, b.r() - 166}) c.vline(x, b.y + 7, b.y + kTopBar - 8, theme::line);
  std::wstring title = model_.offline ? L"无线相机    /    离线剪辑" :
                       model_.demo ? L"无线相机    /    演示工程" : L"无线相机    /    本地工程";
  if (b.w >= 686) c.text(title, top, theme::fontBold, theme::text, Align::Center);
  auto col = status_ == 3 ? theme::rec : status_ == 2 ? theme::warn : status_ == 1 ? theme::ok : theme::dim;
  std::wstring status = status_ == 3 ? L"正在录制" : status_ == 2 ? L"正在导出" :
                        model_.offline ? L"本地素材" : status_ == 1 ? L"已连接" : L"未连接";
  c.fillCircle({b.x + 18, bottom.cy()}, 3.5f, col);
  c.text(status, {b.x + 31, bottom.y, 62, bottom.h}, theme::fontSmall, theme::text);
  c.vline(b.x + 97, bottom.cy() - 7, bottom.cy() + 7, theme::line);
  if (b.w >= 968) {
    c.icon(Icon::Timeline, {b.x + 110, bottom.cy() - 7, 14, 14}, theme::dim);
    c.text(fmt(L"时间线 01    ·    %d 段", std::max(0, clipCount_)),
           {b.x + 131, bottom.y, 184, bottom.h}, theme::fontSmall, theme::dim);
  }
  c.vline(b.r() - 86, bottom.cy() - 7, bottom.cy() + 7, theme::line);
  if (b.w > 900) c.text(L"WirelessCam", {b.r() - 230, bottom.y, 128, bottom.h}, theme::fontSmall, theme::dim, Align::End);
}

void Workspace::paintAll(Canvas& c) {
  static const bool profile = GetEnvironmentVariableW(L"WCAM_PROFILE", nullptr, 0) > 0;
  if (!profile) return Widget::paintAll(c);
  paint(c);
  for (const auto& child : children()) {
    double start = nowSeconds();
    child->paintAll(c);
    auto it = std::find(panels_.begin(), panels_.end(), child.get());
    if (it == panels_.end()) continue;
    c.dc()->Flush();
    spent_[it - panels_.begin()] += nowSeconds() - start;
  }
  if (++frames_ == 240) {
    std::wstring line = L"Profile ms/frame:";
    for (int i = 0; i < 6; ++i) line += fmt(L" %d=%.2f", i + 1, spent_[i] * 1000 / frames_);
    log(line);
    frames_ = 0;
    std::fill(std::begin(spent_), std::end(spent_), 0.0);
  }
}

DeliveryPanel::DeliveryPanel(Model& model, Editor& editor)
    : Panel(7, L"渲染设置"), model_(model), editor_(editor) {
  header()->add<Spacer>();
  header()->add<Label>(L"MP4", theme::fontSmall, theme::dim);
  auto body = std::make_unique<Box>(Box::Dir::Column, 7.f, Insets::all(12));
  range_ = body->add<Segmented>(std::vector<std::wstring>{L"整条时间线", L"选中片段"}, 0,
                                 [this](int) { refresh(); });
  range_->lp.fixed = 26;
  range_->tooltip = L"输出范围，选择整条时间线或当前选中的片段";
  auto line = [&](const wchar_t* key) {
    auto* row = body->add<Box>(Box::Dir::Row, 10.f);
    row->lp.fixed = 19;
    row->add<Label>(key, theme::fontSmall, theme::dim)->lp.fixed = 46;
    auto* field = row->add<Label>(L"", theme::fontSmall, theme::text);
    field->lp.flex = 1;
    return field;
  };
  name_ = line(L"范围");
  length_ = line(L"时长");
  body->add<SectionTitle>(L"视频与音频");
  format_ = line(L"画幅");
  codec_ = line(L"编码");
  line(L"声音")->setText(L"AAC  ·  48 kHz  ·  立体声");
  auto* note = body->add<Label>(L"画幅和编码跟随首段。不同尺寸等比缩放，音量和音轨采用剪辑设置。",
                                 theme::fontSmall, theme::dim);
  note->wrap = true;
  note->lp.fixed = 50;
  state_ = body->add<Label>(L"", theme::fontSmall, theme::dim);
  state_->lp.fixed = 19;
  progress_ = body->add<ProgressBar>(0.f, theme::accent);
  render_ = body->add<Button>(L"选择位置并导出", [this] { editor_.exportVideo(range_->selected() == 1); });
  render_->setIcon(Icon::Export);
  render_->tooltip = L"按渲染设置选择位置并导出视频";
  render_->lp.fixed = 30;
  render_->setOn(true);
  cancel_ = body->add<Button>(L"取消导出", [this] { editor_.cancelExport(); });
  cancel_->lp.fixed = 30;
  setBody(std::make_unique<ScrollView>(std::move(body)));
  refresh();
}

void DeliveryPanel::refresh() {
  bool selected = range_->selected() == 1;
  int count = static_cast<int>(model_.takes.size());
  int index = selected ? model_.selectedTake : 0;
  bool valid = index >= 0 && index < count;
  const Take* first = valid ? &model_.takes[index] : nullptr;
  name_->setText(selected ? first ? fmt(L"第 %d 段", index + 1) : L"尚未选择" : fmt(L"时间线 01  ·  %d 段", count));
  length_->setText(clockText(selected ? first ? first->length : 0 : model_.timelineLength(), true));
  if (first && first->info) {
    const auto& info = *first->info;
    bool rotated = info.rotation % 180 != 0;
    format_->setText(fmt(L"%d × %d", rotated ? info.height : info.width, rotated ? info.width : info.height));
    codec_->setText(info.codec == "h264" ? L"H.264" : info.codec == "hevc" ? L"H.265 / HEVC" : widen(info.codec));
  } else if (first && model_.demo) {
    format_->setText(first->file == "20261225_162817.mp4" ? L"1920 × 1080" : L"3840 × 2160");
    codec_->setText(L"H.264");
  } else {
    format_->setText(L"—");
    codec_->setText(L"—");
  }
  std::wstring reason;
  if (model_.demo) reason = L"演示素材无法导出";
  else if (model_.recording()) reason = L"请先停止录像";
  else if (editor_.importing()) reason = L"等待读取素材";
  else if (!first) reason = selected ? L"请先选择片段" : L"请先添加视频";
  else if (first->info && first->info->codec != "h264" && first->info->codec != "hevc")
    reason = L"首段需为 H.264 或 H.265";
  else {
    for (int i = index; i < (selected ? index + 1 : count); ++i) {
      const auto& take = model_.takes[i];
      if (take.live || !take.info || !take.error.empty()) {
        reason = fmt(take.error.empty() ? L"等待第 %d 段准备完成" : L"第 %d 段需要重新关联", i + 1);
        break;
      }
    }
  }
  bool busy = editor_.exporting();
  range_->setEnabled(!busy);
  render_->setEnabled(reason.empty() && !busy);
  render_->setVisible(!busy);
  cancel_->setVisible(busy);
  progress_->setVisible(busy);
  state_->color = busy || reason.empty() ? theme::ok : theme::warn;
  if (busy) {
    float v = std::clamp(editor_.exportProgress(), 0.f, 1.f);
    state_->setText(fmt(L"正在导出   %d%%", static_cast<int>(v * 100)));
    if (v != progress_->value) {
      progress_->value = v;
      progress_->invalidate();
    }
  } else state_->setText(reason.empty() ? L"准备就绪" : reason);
}

}  // namespace app
