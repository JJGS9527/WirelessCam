#include "app/PromptPanel.h"
#include "app/PromptLayout.h"
#include "app/Json.h"

#include "ui/Window.h"
#include "wcam_core.h"

#include <shobjidl.h>

#include <algorithm>
#include <cmath>

namespace app {

using namespace ui;

namespace {

// Gives every child the full bounds; only one child is visible at a time.
class Stack : public Widget {
 public:
  void layout() override {
    for (const auto& c : children()) c->setBounds(bounds());
  }
  bool acceptsMouse() const override { return false; }
};

std::wstring pickScriptFile(HWND owner) {
  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
  COMDLG_FILTERSPEC types[] = {{L"文稿（*.txt; *.docx）", L"*.txt;*.docx"}, {L"所有文件", L"*.*"}};
  dialog->SetFileTypes(2, types);
  dialog->SetTitle(L"打开提词器文稿");
  if (FAILED(dialog->Show(owner))) return {};
  ComPtr<IShellItem> item;
  if (FAILED(dialog->GetResult(&item))) return {};
  PWSTR path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
  std::wstring out = path;
  CoTaskMemFree(path);
  return out;
}

}  // namespace

// ---------------------------------------------------------------------------------------------

namespace {

class PromptGrip final : public Widget {
 public:
  PromptGrip(PromptState& state, const float& travel) : state_(state), travel_(travel) {
    tooltip = L"上下拖动提词条，双击回到顶部";
  }
  std::function<void(bool)> onChanged;
  Cursor cursor() const override { return Cursor::SizeNS; }

  void paint(Canvas& c) override {
    const Rect b = bounds();
    const Color ink = hovered() || pressed() ? theme::accent : kWhite.withAlpha(0.60f);
    for (int i = -1; i <= 1; ++i) {
      for (float dx : {-2.4f, 2.4f}) c.fillCircle({b.cx() + dx, b.cy() + 5 * i}, 1.25f, ink);
    }
  }
  bool onMouseDown(const MouseEvent& e) override {
    if (e.button != 0) return false;
    start_ = state_.overlayY;
    anchor_ = e.pos.y;
    reset_ = e.clicks == 2;
    if (reset_) move(0);
    return true;
  }
  void onMouseMove(const MouseEvent& e) override {
    if (pressed() && !reset_ && travel_ > 0) move(clampf(start_ + (e.pos.y - anchor_) / travel_, 0, 1));
  }
  void onMouseUp(const MouseEvent& e) override {
    if (e.cancelled) move(start_);
    if (state_.overlayY != start_ && onChanged) onChanged(true);
  }

 private:
  void move(float position) {
    state_.overlayY = position;
    invalidate();
  }
  PromptState& state_;
  const float& travel_;
  float start_ = 0, anchor_ = 0;
  bool reset_ = false;
};

constexpr float kOverlayPad = 30.f;
constexpr float kOverlayLeading = 1.38f;

}  // namespace

TeleprompterView::TeleprompterView(PromptState& state, Style style) : s_(state), style_(style) {
  if (style_ != Style::Overlay) return;
  play_ = add<Button>(Icon::Play, [this] {
    s_.toggleScroll();
    if (onChanged) onChanged(false);
  });
  play_->flat = true;
  play_->padX = 0;
  play_->iconSize = 14;
  play_->tooltip = L"滚动或暂停画面提词，速度跟随提词器";
  auto* handle = add<PromptGrip>(state, travel_);
  handle->onChanged = [this](bool save) { if (onChanged) onChanged(save); };
  grip_ = handle;
}

void TeleprompterView::placeOverlay(Rect viewport, Rect picture) {
  // Use the same HUD bounds as the recording timer. A portrait picture can borrow its side bars.
  const Rect hud = picture.w < viewport.w * 0.75f ? viewport : picture;
  const float width = std::min({viewport.w - 16.f, std::max(330.f, viewport.w * 0.86f), 740.f});
  const float y0 = hud.y + std::min(36.f, hud.h * 0.25f);
  const float y1 = hud.b() - (hud.h >= 188 ? 34.f : 5.f);
  const float maxHeight = std::min(y1 - y0, std::max(48.f, hud.h * 0.36f));
  const float size = std::min(s_.fontSize, std::max(13.f, std::min((width - kOverlayPad * 2) / 8,
                                                               (maxHeight - 10) / (2 * kOverlayLeading))));
  const float height = 2 * kOverlayLeading * size + 10;
  travel_ = std::max(0.f, y1 - y0 - height);
  const float top = std::min(y0 + s_.overlayY * travel_, viewport.b() - height);
  setBounds({viewport.cx() - width * 0.5f, top, width, height});
  overlaySize_ = size;
}

void TeleprompterView::layout() {
  if (style_ != Style::Overlay) return;
  const Rect b = bounds();
  play_->setBounds({b.x + 3, b.cy() - 14, 26, 28});
  grip_->setBounds({b.r() - kOverlayPad, b.y, kOverlayPad, b.h});
}

Cursor TeleprompterView::cursor() const {
  if (style_ == Style::Overlay) return Cursor::Cross;
  return style_ == Style::Popout ? Cursor::Hand : Cursor::Arrow;
}

void TeleprompterView::build(float width, float size) {
  const bool overlay = style_ == Style::Overlay;
  paras_.clear();
  lines_.clear();
  float top = 0;
  lineHeight_ = size * (overlay ? kOverlayLeading : 1.55f);
  const float gap = overlay ? 0 : size * 0.67f;
  const Font font{size, overlay ? 600 : 400};
  units_ = 0;
  // DirectWrite reports UTF-16 lengths for each wrapped line. Keep the reading position in text
  // coordinates so the dock, pop-out and monitor can have different widths and font sizes.
  std::vector<DWRITE_LINE_METRICS> metrics;
  std::vector<DWRITE_CLUSTER_METRICS> clusters;
  if (s_.wordInteriors.size() != s_.paragraphs.size()) s_.wordInteriors = promptWords(s_.paragraphs);
  for (const auto& text : s_.paragraphs) {
    Para p;
    p.top = top;
    p.layout = Graphics::get().newLayout(text, font, width, 100000.f, true);
    clusters.resize(text.size());
    UINT32 n = 0;
    if (SUCCEEDED(p.layout->GetClusterMetrics(clusters.data(), static_cast<UINT32>(clusters.size()), &n))) {
      const auto display = wrapPrompt(text, {clusters.data(), n}, width, s_.wordInteriors[paras_.size()]);
      if (!display.empty()) p.layout = Graphics::get().newLayout(display, font, width, 100000.f, true);
    }
    p.layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineHeight_, Graphics::get().baselineFor(size, lineHeight_));
    if (overlay) p.layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    DWRITE_TEXT_METRICS m{};
    p.layout->GetMetrics(&m);
    p.height = m.height;
    metrics.resize(m.lineCount);
    UINT32 count = 0;
    if (SUCCEEDED(p.layout->GetLineMetrics(metrics.data(), m.lineCount, &count))) {
      double position = units_;
      for (UINT32 i = 0; i < count; ++i) {
        lines_.push_back({top + i * lineHeight_, position, paras_.size()});
        // Soft breaks are for display only. The dock and monitor may insert different breaks.
        position += metrics[i].length - metrics[i].newlineLength;
      }
    }
    units_ += text.size() + 1;
    top += p.height + gap;
    paras_.push_back(std::move(p));
  }
  for (auto& line : lines_) line.position /= units_;
  scrollRange_ = lines_.empty() ? 0 : lines_.back().y;
  revision_ = s_.revision;
  builtWidth_ = width;
  builtSize_ = size;
}

size_t TeleprompterView::currentLine() const {
  if (s_.progress <= 0 || lines_.empty()) return 0;
  const auto next = std::upper_bound(lines_.begin(), lines_.end(), s_.progress,
                                     [](double t, const Line& line) { return t < line.position; });
  return static_cast<size_t>(next - lines_.begin() - 1);
}

float TeleprompterView::offset() const {
  const auto i = currentLine();
  if (i + 1 >= lines_.size()) return scrollRange_;
  const auto& a = lines_[i];
  const auto& b = lines_[i + 1];
  const double fraction = (s_.progress - a.position) / (b.position - a.position);
  return a.y + static_cast<float>(fraction) * (b.y - a.y);
}

void TeleprompterView::seek(float y) {
  if (y <= 0) { s_.progress = 0; return; }
  if (y >= scrollRange_) { s_.progress = 1; return; }
  auto next = std::upper_bound(lines_.begin(), lines_.end(), y,
                               [](float value, const Line& line) { return value < line.y; });
  const auto& prev = *(next - 1);
  s_.progress = prev.position + (next->position - prev.position) * ((y - prev.y) / (next->y - prev.y));
}

void TeleprompterView::advance() {
  if (!s_.playing) { s_.lastTick = 0; return; }
  // A mirrored view repaints, but only the visible monitor drives scrolling.
  animate();
  if (style_ != Style::Overlay && s_.overlayVisible) return;
  const double now = nowSeconds();
  const double dt = s_.lastTick > 0 ? std::clamp(now - s_.lastTick, 0., 0.1) : 0;
  s_.lastTick = now;
  if (scrollRange_ > 0) {
    // Count real text, not empty space at each sentence end. Keep the speed constant even when
    // alternating between very short sentences and long ones or showing paragraph gaps.
    const double chars = units_ * lines_.back().position;
    const float pxPerSec = static_cast<float>(s_.charsPerSecond() * scrollRange_ / std::max(1., chars));
    seek(offset() + static_cast<float>(dt) * pxPerSec);
  }
  if (s_.progress >= 1 || scrollRange_ <= 0) {
    s_.progress = 1;
    s_.playing = false;
    if (onChanged) onChanged(false);
  }
}

void TeleprompterView::paintOverlay(Canvas& c) {
  const Rect b = bounds();
  c.fillRound(b, 8, Color::rgb(0x080b10, 0.78f));
  c.strokeRound(b, 8, kWhite.withAlpha(0.17f));
  play_->setIcon(s_.playing ? Icon::Pause : Icon::Play);
  play_->textColor = s_.playing ? theme::accent : kWhite;

  if (lines_.empty()) return;
  // Follow the same continuous reading position even while paused. The fade belongs to the
  // viewport, not the moving glyphs, so a line never disappears just before a line break.
  const Rect text{b.x + kOverlayPad, b.y + 3, builtWidth_, b.h - 6};
  const float origin = b.y + 5 + (lines_.size() == 1 ? lineHeight_ * 0.5f : 0.f) - offset();
  const Color next = Color::rgb(0xcbd1d8);
  auto ink = c.linearBrush({text.x, text.y}, {text.x, text.b()},
                           {{0, kWhite.withAlpha(0)}, {0.12f, kWhite}, {0.46f, kWhite},
                            {0.75f, next}, {0.88f, next}, {1, next.withAlpha(0)}});
  ID2D1Brush* brush = ink ? static_cast<ID2D1Brush*>(ink.Get()) : c.brush(kWhite);
  c.pushClip(text);
  const auto aa = c.dc()->GetTextAntialiasMode();
  c.dc()->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  for (size_t i = lines_[currentLine()].paragraph; i < paras_.size(); ++i) {
    const auto& p = paras_[i];
    const float y = origin + p.top;
    if (y >= text.b()) break;
    c.dc()->DrawTextLayout({text.x, y}, p.layout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
  }
  c.dc()->SetTextAntialiasMode(aa);
  c.popClip();
  if (s_.progress > 0 && scrollRange_ > 0) {
    c.fillRound({text.x, b.b() - 3, text.w * static_cast<float>(s_.progress), 1.5f}, 0.75f, theme::accent);
  }
}

void TeleprompterView::paint(Canvas& c) {
  const Rect b = bounds();
  const bool overlay = style_ == Style::Overlay;
  const bool popout = style_ == Style::Popout;
  const float scale = popout ? 2.f : 1.f;
  const float size = overlay ? overlaySize_ : s_.fontSize * scale;
  const float padX = overlay ? kOverlayPad : 14 * scale;
  const Rect area = b.inset(Insets{padX, 14 * scale, padX, 0});
  if (area.w <= 0 || size <= 0) return;
  if (builtWidth_ != area.w || builtSize_ != size || revision_ != s_.revision) build(area.w, size);
  advance();
  if (overlay) return paintOverlay(c);

  Color fadeTo = popout ? Color::rgb(0x101114) : theme::panel;
  if (popout) c.fillRect(b, fadeTo);
  const float bandTop = b.y + b.h * 0.33f, bandH = lineHeight_ * 2.15f;
  const float center = bandTop + bandH * 0.5f;
  const float top = center - lineHeight_ * 0.5f - offset();
  c.pushClip(b);
  if (paras_.empty()) {
    c.textWrapped(L"点“编辑”输入文稿，或用“打开”读取 TXT、Word 文件。", area, Font{15 * scale, 400}, theme::dim);
  }
  bool foundCurrent = false;
  for (const auto& p : paras_) {
    const float y = top + p.top;
    if (y > b.b()) break;
    if (y + p.height < b.y) continue;
    bool current = !foundCurrent && center < y + p.height + size * 0.335f;
    foundCurrent = foundCurrent || current;
    c.layout(p.layout.Get(), {area.x, std::round(y * c.scale()) / c.scale()}, current ? kWhite : Color::rgb(0x9aa1ab));
  }
  c.fillRect({b.x, bandTop, b.w, bandH}, theme::accent.withAlpha(0.07f));
  c.hline(b.x, b.r(), bandTop, theme::accent.withAlpha(0.5f));
  c.hline(b.x, b.r(), bandTop + bandH, theme::accent.withAlpha(0.5f));
  float fh = 40 * scale;
  c.fillLinear({b.x, b.b() - fh, b.w, fh}, 0, {b.x, b.b() - fh}, {b.x, b.b()},
               {{0, fadeTo.withAlpha(0)}, {1, fadeTo}});
  c.popClip();
}

bool TeleprompterView::onWheel(const MouseEvent& e) {
  if (e.horizontal || scrollRange_ <= 0) return false;
  if (style_ == Style::Overlay && std::abs(e.wheel) == 1) {
    // Whole mouse-wheel notches always land on a line boundary, including at fractional DPI.
    size_t i = currentLine();
    if (e.wheel < 0) i = std::min(i + 1, lines_.size() - 1);
    else if (i > 0) --i;
    s_.progress = i + 1 == lines_.size() ? 1 : lines_[i].position;
  } else {
    seek(offset() - e.wheel * lineHeight_ * (style_ == Style::Overlay ? 1 : 2));
  }
  invalidate();
  if (onChanged) onChanged(false);
  return true;
}

bool TeleprompterView::onMouseDown(const MouseEvent& e) {
  // Leave clicks on the monitor text to VideoView for tap-to-focus.
  if (style_ != Style::Popout || e.button != 0) return false;
  s_.toggleScroll();
  invalidate();
  if (onChanged) onChanged(false);
  return true;
}

// ---------------------------------------------------------------------------------------------

PromptPanel::PromptPanel(Model& model) : Panel(3, L"提词器"), model_(model), p_(model.prompt) {
  header()->add<Spacer>();
  header()->add<Button>(L"打开", [this] { openFile(); })->tooltip = L"打开 TXT 或 Word（.docx）文件";
  edit_ = header()->add<Button>(L"编辑", [this] { setEditing(!p_.editing); });
  edit_->tooltip = L"直接输入或粘贴文稿，完成后自动按句换行";
  pop_ = header()->add<Button>(L"弹出", [this] {
    if (p_.poppedOut) {
      if (onPopIn) onPopIn();
    } else if (onPopOut) {
      onPopOut();
    }
  });
  pop_->tooltip = L"在单独的窗口里显示提词器";

  auto body = std::make_unique<Box>(Box::Dir::Column);
  auto stack = std::make_unique<Stack>();
  stack->lp.flex = 1;
  view_ = stack->add<TeleprompterView>(p_);
  view_->onChanged = [this](bool persist) { refresh(persist); };
  editor_ = stack->add<TextEdit>();
  editor_->onChange = [this] { changed(); };
  editor_->setVisible(false);
  editor_->placeholder = L"在这里输入或粘贴文稿，每段一行。";
  editor_->pad = Insets{10, 8, 10, 8};
  auto popped = std::make_unique<Box>(Box::Dir::Column, 10.f, Insets::all(16));
  popped->justify = Align::Center;
  auto* note = popped->add<Label>(L"提词器已在单独窗口中显示", theme::fontBase, theme::dim);
  note->align = Align::Center;
  note->lp.cross = Align::Center;
  popped->add<Button>(L"收回", [this] {
    if (onPopIn) onPopIn();
  })->lp.cross = Align::Center;
  popped_ = stack->addChild(std::move(popped));
  popped_->setVisible(false);
  body->addChild(std::move(stack));

  auto bar = std::make_unique<Bar>(Box::Dir::Column, 6.f, Insets{8, 7, 8, 7});
  auto row1 = std::make_unique<Box>(Box::Dir::Row, 6.f);
  row1->lp.fixed = 24;
  row1->add<Label>(L"字号", theme::fontSmall, theme::dim);
  row1->add<Button>(L"A−", [this] {
    p_.fontSize = std::max(12.f, p_.fontSize - 2);
    refresh(true);
  })->tooltip = L"字小一点";
  row1->add<Button>(L"A+", [this] {
    p_.fontSize = std::min(64.f, p_.fontSize + 2);
    refresh(true);
  })->tooltip = L"字大一点";
  row1->add<Spacer>();
  row1->add<Button>(Icon::Reset, [this] {
    p_.progress = 0;
    p_.playing = false;
    p_.lastTick = 0;
    refresh(false);
  })->tooltip = L"回到开头";
  play_ = row1->add<Button>(L"滚动", [this] {
    p_.toggleScroll();
    refresh(false);
  });
  play_->setIcon(Icon::Play);
  bar->addChild(std::move(row1));

  auto row2 = std::make_unique<Box>(Box::Dir::Row, 6.f);
  row2->lp.fixed = 24;
  row2->add<Label>(L"速度", theme::fontSmall, theme::dim);
  auto* speed = row2->add<Slider>(0.f, 1.f, p_.speed, [this](float v) {
    p_.speed = v;
    changed();
    speedText_->setText(p_.speedText());
  });
  speed->lp.flex = 1;
  speed->tooltip = L"滚动速度（每秒读多少字）";
  speedText_ = row2->add<Label>(p_.speedText(), theme::fontSmall, theme::text);
  speedText_->align = Align::End;
  speedText_->lp.fixed = 58;
  bar->addChild(std::move(row2));

  auto row3 = std::make_unique<Box>(Box::Dir::Row, 6.f);
  row3->lp.fixed = 20;
  row3->add<CheckBox>(L"开始录像时自动滚动", p_.autoStart, [this](bool on) {
    p_.autoStart = on;
    changed();
  });
  row3->add<Spacer>();
  overlay_ = row3->add<CheckBox>(L"叠到预览", p_.overlay, [this](bool on) {
    if (on != p_.overlay) toggleOverlay();
  });
  overlay_->tooltip = L"在录制预览上叠加文稿，仅供监看，不写入成片";
  bar->addChild(std::move(row3));
  body->addChild(std::move(bar));
  setBody(std::move(body));
}

void PromptPanel::toggleOverlay() {
  p_.overlay = !p_.overlay;
  overlay_->setChecked(p_.overlay);
  if (!p_.overlay) p_.overlayVisible = false;
  refresh(true);
  if (p_.overlay && window() && !model_.showPromptOverlay()) {
    if (p_.editing) window()->toast(L"点击「完成」后，提词将叠到录像预览上。");
    else if (p_.paragraphs.empty()) window()->toast(L"请先打开或输入提词文稿。");
    else window()->toast(L"已开启画面提词，手机连接后在录像投屏中显示。");
  }
}

void PromptPanel::refresh(bool persist) {
  if (persist) changed();
  invalidate();
  if (onRefresh) onRefresh();
}

void PromptPanel::changed() {
  if (!model_.demo) draftDue_ = nowSeconds() + 1;
}

bool PromptPanel::saveDraft(const std::wstring& path, bool force) {
  if (model_.demo || draftDue_ == 0 || (!force && nowSeconds() < draftDue_)) return true;
  // The scrolling view omits blank lines. Preserve them and the original whitespace in a draft.
  std::wstring text = p_.editing ? editor_->text() : p_.joined();
  std::string draft = json::Object()
      .add("version", 1).raw("documents", "[" + json::quote(text) + "]")
      .add("fontSize", static_cast<double>(p_.fontSize)).add("speed", static_cast<double>(p_.speed))
      .add("autoStart", p_.autoStart).add("editing", p_.editing)
      .add("overlay", p_.overlay).add("overlayY", static_cast<double>(p_.overlayY)).str();
  if (!json::saveState(path, draft)) {
    if (window() && (!saveFailed_ || force)) window()->toast(L"提词稿保存失败，请检查磁盘空间和文件夹权限。", 5);
    draftDue_ = nowSeconds() + 5;
    saveFailed_ = true;
    return false;
  }
  draftDue_ = 0;
  saveFailed_ = false;
  return true;
}

void PromptPanel::restoreDraft(const std::wstring& text, bool editing, bool recovered) {
  if (editing) {
    setEditing(true);
    editor_->setText(text);
  }
  draftDue_ = recovered ? nowSeconds() + 1 : 0;
}

void PromptPanel::setEditing(bool on) {
  if (on == p_.editing) return;
  p_.editing = on;
  changed();
  if (on) {
    p_.playing = false;
    editor_->setText(p_.joined());
    editor_->setVisible(true);
    view_->setVisible(false);
    if (window()) window()->setFocus(editor_);
  } else {
    p_.setText(editor_->text());
    editor_->setVisible(false);
    view_->setVisible(!p_.poppedOut);
  }
  edit_->setText(on ? L"完成" : L"编辑");
  edit_->setOn(on);
  refresh(false);
}

void PromptPanel::setPoppedOut(bool on) {
  if (on) setEditing(false);
  p_.poppedOut = on;
  view_->setVisible(!on && !p_.editing);
  popped_->setVisible(on);
  pop_->setText(on ? L"收回" : L"弹出");
  pop_->setOn(on);
  refresh(false);
}

void PromptPanel::openFile() {
  Window* w = window();
  if (!w) return;
  std::wstring path = pickScriptFile(w->hwnd());
  if (!path.empty()) openPath(path);
}

bool PromptPanel::openPath(const std::wstring& path) {
  Window* w = window();
  if (!w) return false;
  std::string utf8 = narrow(path);
  WcamStr out{};
  int code = wcam_read_script(reinterpret_cast<const uint8_t*>(utf8.data()), utf8.size(), &out);
  std::wstring text = widen(std::string_view(reinterpret_cast<const char*>(out.ptr), out.len));
  wcam_str_free(out);
  if (code != 0) {
    w->toast(text.empty() ? L"打不开这个文件。" : text, 4);
    log(L"Prompt: open failed: " + path + L": " + text);
    return false;
  }
  p_.playing = false;
  p_.setText(text);
  changed();
  if (p_.editing) editor_->setText(p_.joined());
  size_t slash = path.find_last_of(L"\\/");
  w->toast(fmt(L"已打开 %s（%d 段）", path.substr(slash == std::wstring::npos ? 0 : slash + 1).c_str(),
               static_cast<int>(p_.paragraphs.size())));
  refresh(false);
  return true;
}

bool PromptPanel::onKeyDown(const KeyEvent& e) {
  if (e.ctrl && e.vk == 'S' && p_.editing) {
    if (!e.repeat && onSave) onSave();
    return true;
  }
  if (e.vk == VK_ESCAPE && p_.editing) {
    setEditing(false);
    if (window()) window()->setFocus(nullptr);
    return true;
  }
  return false;
}

void PromptPanel::paint(Canvas& c) {
  Panel::paint(c);
  play_->setText(p_.playing ? L"暂停" : L"滚动");
  play_->setIcon(p_.playing ? Icon::Pause : Icon::Play);
  play_->setOn(!p_.playing);
  play_->setEnabled(!p_.editing);
}

}  // namespace app
