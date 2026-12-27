#include "app/PromptPanel.h"
#include "app/Json.h"

#include "ui/Window.h"
#include "wcam_core.h"

#include <shobjidl.h>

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

TeleprompterView::TeleprompterView(PromptState& state, float scale, Color background)
    : s_(state), scale_(scale), bg_(background) {}

void TeleprompterView::build(float width, float size) {
  paras_.clear();
  total_ = 0;
  float lh = size * 1.55f, gap = size * 0.67f;
  Font f{size, 400};
  for (const auto& text : s_.paragraphs) {
    Para p;
    p.layout = Graphics::get().newLayout(text, f, width, 100000.f, true);
    p.layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lh, Graphics::get().baselineFor(size, lh));
    DWRITE_TEXT_METRICS m{};
    p.layout->GetMetrics(&m);
    p.height = m.height;
    total_ += p.height + gap;
    paras_.push_back(std::move(p));
  }
  if (!paras_.empty()) total_ -= gap;
  built_ = s_.paragraphs;
  builtWidth_ = width;
  builtSize_ = size;
}

void TeleprompterView::paint(Canvas& c) {
  Rect b = bounds();
  if (bg_.a > 0) c.fillRect(b, bg_);
  float size = s_.fontSize * scale_;
  float lh = size * 1.55f, gap = size * 0.67f;
  float padX = 14 * scale_;
  Rect area = b.inset(Insets{padX, 14 * scale_, padX, 0});
  if (builtWidth_ != area.w || builtSize_ != size || built_ != s_.paragraphs) build(area.w, size);

  // The script runs from its first line centred in the reading band (progress 0) to its last
  // line centred in the band (progress 1).
  float bandTop = b.y + b.h * 0.33f, bandH = lh * 2.15f;
  float firstLineY = bandTop + (bandH - lh) * 0.5f;
  float minOff = area.y - firstLineY;
  float maxOff = std::max(minOff, minOff + total_ - lh);
  float range = maxOff - minOff;
  scrollRange_ = range;
  lineHeight_ = lh;
  if (s_.playing) {
    double now = nowSeconds();
    double dt = s_.lastTick > 0 ? std::min(0.1, now - s_.lastTick) : 0;
    s_.lastTick = now;
    float charsPerLine = std::max(1.f, area.w / size);
    float pxPerSec = s_.charsPerSecond() / charsPerLine * lh;
    if (range > 0) s_.progress += static_cast<float>(dt) * pxPerSec / range;
    if (s_.progress >= 1 || range <= 0) {
      s_.progress = 1;
      s_.playing = false;
    }
    animate();
  } else {
    s_.lastTick = 0;
  }
  float off = minOff + clampf(s_.progress, 0, 1) * range;

  c.pushClip(b);
  if (paras_.empty()) {
    c.textWrapped(L"点“编辑”输入文稿，或用“打开”读取 TXT、Word 文件。", area, Font{15 * scale_, 400}, theme::dim);
  }
  // The paragraph at the band is white; between two paragraphs, the next one is.
  float y = area.y - off, center = bandTop + bandH * 0.5f;
  bool foundCurrent = false;
  for (const auto& p : paras_) {
    bool current = !foundCurrent && center < y + p.height + gap * 0.5f;
    foundCurrent = foundCurrent || current;
    if (y + p.height >= b.y && y <= b.b()) {
      c.layout(p.layout.Get(), {area.x, std::round(y * c.scale()) / c.scale()}, current ? kWhite : Color::rgb(0x9aa1ab));
    }
    y += p.height + gap;
  }
  c.fillRect({b.x, bandTop, b.w, bandH}, theme::accent.withAlpha(0.07f));
  c.hline(b.x, b.r(), bandTop, theme::accent.withAlpha(0.5f));
  c.hline(b.x, b.r(), bandTop + bandH, theme::accent.withAlpha(0.5f));
  Color fadeTo = bg_.a > 0 ? bg_ : theme::panel;
  float fh = 40 * scale_;
  c.fillLinear({b.x, b.b() - fh, b.w, fh}, 0, {b.x, b.b() - fh}, {b.x, b.b()},
               {{0, fadeTo.withAlpha(0)}, {1, fadeTo}});
  c.popClip();
}

bool TeleprompterView::onWheel(const MouseEvent& e) {
  if (e.horizontal || scrollRange_ <= 0) return false;
  s_.progress = clampf(s_.progress - e.wheel * lineHeight_ * 2 / scrollRange_, 0, 1);
  invalidate();
  return true;
}

bool TeleprompterView::onMouseDown(const MouseEvent& e) {
  if (!clickToggles || e.button != 0) return false;
  s_.playing = !s_.playing;
  if (s_.playing && s_.progress >= 1) s_.progress = 0;
  invalidate();
  return true;
}

// ---------------------------------------------------------------------------------------------

PromptPanel::PromptPanel(Model& model) : Panel(3, L"提词器"), model_(model), p_(model.prompt) {
  header()->add<Spacer>();
  header()->add<Button>(L"打开", [this] { openFile(); })->tooltip = L"打开 TXT 或 Word（.docx）文件";
  edit_ = header()->add<Button>(L"编辑", [this] { setEditing(!p_.editing); });
  edit_->tooltip = L"直接输入或粘贴文稿";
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
  view_ = stack->add<TeleprompterView>(p_, 1.f, kTransparent);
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
    changed();
    invalidate();
  })->tooltip = L"字小一点";
  row1->add<Button>(L"A+", [this] {
    p_.fontSize = std::min(64.f, p_.fontSize + 2);
    changed();
    invalidate();
  })->tooltip = L"字大一点";
  row1->add<Spacer>();
  row1->add<Button>(Icon::Reset, [this] {
    p_.progress = 0;
    p_.playing = false;
    invalidate();
  })->tooltip = L"回到开头";
  play_ = row1->add<Button>(L"滚动", [this] {
    p_.playing = !p_.playing;
    if (p_.playing && p_.progress >= 1) p_.progress = 0;
    p_.lastTick = 0;
    invalidate();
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
  bar->addChild(std::move(row3));
  body->addChild(std::move(bar));
  setBody(std::move(body));
}

void PromptPanel::changed() {
  if (!model_.demo) draftDue_ = nowSeconds() + 1;
}

bool PromptPanel::saveDraft(const std::wstring& path, bool force) {
  if (model_.demo || draftDue_ == 0 || (!force && nowSeconds() < draftDue_)) return true;
  // The scrolling view omits blank lines, but a draft left in the editor retains them.
  std::wstring text = p_.editing ? editor_->text() : p_.joined();
  std::string draft = json::Object()
      .add("version", 1).raw("documents", "[" + json::quote(text) + "]")
      .add("fontSize", static_cast<double>(p_.fontSize)).add("speed", static_cast<double>(p_.speed))
      .add("autoStart", p_.autoStart).add("editing", p_.editing).str();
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
  invalidate();
}

void PromptPanel::setPoppedOut(bool on) {
  if (on) setEditing(false);
  p_.poppedOut = on;
  view_->setVisible(!on && !p_.editing);
  popped_->setVisible(on);
  pop_->setText(on ? L"收回" : L"弹出");
  pop_->setOn(on);
  invalidate();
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
  invalidate();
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
