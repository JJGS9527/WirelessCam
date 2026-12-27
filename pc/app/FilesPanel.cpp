#include "app/FilesPanel.h"
#include "app/DemoScene.h"

#include "ui/Window.h"

#include <shellapi.h>
#include <shlobj.h>

namespace app {

using namespace ui;

namespace {

// One entry of the list (".item" in the mockup).
class FileRow : public Widget {
 public:
  FileRow(Model& m, int index, FilesPanel* panel) : model_(m), index_(index), panel_(panel) {}

  Size measure(float w) override {
    const FileItem& f = model_.files[index_];
    bool progress = f.state == FileState::Transferring || f.state == FileState::Aligning;
    return {w, 6 + 17 + 1 + 15 + 3 + 16 + (progress ? 7.f : 0.f) + 6};
  }

  void paint(Canvas& c) override {
    const FileItem& f = model_.files[index_];
    bool sel = model_.selectedFile == index_;
    Rect r = bounds();
    bool grid = panel_->gridView();
    Color base = sel ? Color::rgb(0x404143) : hovered() ? Color::rgb(0x343537) : theme::panel;
    c.fillRect(r, base);
    if (sel && !grid) c.fillRect({r.x, r.y, 2, r.h}, theme::accent);
    if (!grid) c.hline(r.x + 5, r.r() - 5, r.b(), theme::lineSoft);

    // Thumbnail
    Rect th = grid ? Rect{r.x + 2, r.y + 2, r.w - 4, r.h - 26} : Rect{r.x + 7, r.y + 7, 64, 36};
    Color a = Color::rgb(0x46505f), b = Color::rgb(0x262b33);
    if (f.kind == FileKind::Photo) {
      a = Color::rgb(0x5a5240);
      b = Color::rgb(0x2b2a26);
    }
    if (f.state == FileState::Recording || f.state == FileState::Failed) {
      a = Color::rgb(0x6b3b3d);
      b = Color::rgb(0x2b2223);
    }
    c.fillLinear(th, 1, {th.x, th.y}, {th.r(), th.b()}, {{0, a}, {1, b}});
    Color thumbText = Color::rgb(0xcfd6e4);
    if (model_.demo || (f.state != FileState::Failed && !f.path.empty() && panel_->thumbnails.draw(c, f.path, 0, th))) {
      if (model_.demo) drawDemoScene(c, th, index_, index_ * 17.);
      if (f.kind == FileKind::Video) {
        c.fillCircle({th.x + 9, th.b() - 9}, 7, Color::rgb(0, 0.65f));
        c.icon(Icon::Play, {th.x + 5, th.b() - 13, 8, 8}, kWhite);
      }
    } else if (f.state == FileState::Recording) {
      c.fillCircle({th.x + 15, th.cy()}, 3.5f, theme::rec);
      c.text(L"REC", {th.x + 22, th.y, 40, th.h}, theme::fontSmall, thumbText);
    } else if (f.kind == FileKind::Photo) {
      c.text(L"照片", th, theme::fontSmall, thumbText, Align::Center);
    } else {
      c.icon(Icon::Play, {th.cx() - 7, th.cy() - 7, 14, 14}, thumbText);
    }

    float x = th.r() + 8, w = std::max(0.f, r.r() - 6 - x);
    float y = r.y + 6;
    if (grid) {
      c.strokeRound(th, 1, sel ? theme::accent : theme::bg, sel ? 2.f : c.px());
      c.text(f.name, {r.x + 4, th.b() + 1, r.w - 8, 21}, theme::fontTiny, theme::text, Align::Center);
      x = th.x + 4;
      w = th.w - 8;
      y = th.y + 4;
    } else {
      c.text(f.name, {x, y, w, 17}, theme::fontBase, theme::text);
      y += 18;
      c.text(f.meta, {x, y, w, 15}, theme::fontTiny, theme::dim);
      y += 18;
    }
    std::wstring badge;
    Color bg, fg;
    switch (f.state) {
      case FileState::Recording:
        badge = L"录制中";
        bg = Color::rgb(0x45201f);
        fg = Color::rgb(0xff8a8a);
        break;
      case FileState::OnPhone:
        badge = L"在手机上";
        bg = Color::rgb(0x23314a);
        fg = Color::rgb(0x9cc2ff);
        break;
      case FileState::Transferring:
        badge = fmt(L"从手机传输 %d%%", static_cast<int>(f.progress * 100));
        bg = Color::rgb(0x3b3220);
        fg = Color::rgb(0xe9c46a);
        break;
      case FileState::Aligning:
        badge = fmt(L"正在对齐声音 %d%%", static_cast<int>(f.progress * 100));
        bg = Color::rgb(0x3b3220);
        fg = Color::rgb(0xe9c46a);
        break;
      case FileState::Merged:
        badge = L"已合成";
        bg = Color::rgb(0x1f3b27);
        fg = Color::rgb(0x7ee28f);
        break;
      case FileState::Saved:
        badge = L"已保存";  // a video kept with the phone's sound says so in its details
        bg = Color::rgb(0x1f3b27);
        fg = Color::rgb(0x7ee28f);
        break;
      case FileState::Failed:
        badge = L"出错";
        bg = Color::rgb(0x45201f);
        fg = Color::rgb(0xff8a8a);
        break;
    }
    if (!f.note.empty()) badge = f.note;
    tooltip = (f.path.empty() ? f.name : f.path) + L"\n" + f.meta + L"\n" + badge;
    if (!model_.demo && f.kind == FileKind::Video && (f.state == FileState::Saved || f.state == FileState::Merged))
      tooltip += L"\n拖到时间线切点可插入视频";
    if (grid && (f.state == FileState::Saved || f.state == FileState::Merged)) return;
    float bw = std::ceil(Graphics::get().measure(badge, theme::fontTiny).w) + 12;
    Rect br{x, y, std::min(bw, w), 16};
    c.fillRound(br, 3, bg);
    c.text(badge, {br.x + 6, br.y, br.w - 12, br.h}, theme::fontTiny, fg, bw <= w ? Align::Center : Align::Start);

    if (f.state == FileState::Transferring || f.state == FileState::Aligning) {
      Rect pr{x, br.b() + 4, w, 3};
      c.fillRound(pr, 1.5f, Color::rgb(0x3a3d43));
      c.fillRound({pr.x, pr.y, pr.w * clampf(f.progress, 0, 1), pr.h}, 1.5f, theme::warn);
    }
  }

  bool onMouseDown(const MouseEvent& e) override {
    if (e.button != 0) return false;
    model_.selectedFile = index_;
    panel_->invalidate();
    if (panel_->onSelection) panel_->onSelection();
    panel_->pressFile(index_, e.pos);
    return true;
  }

  void onMouseMove(const MouseEvent& e) override {
    if (pressed()) panel_->dragFile(e, false);
  }

  void onMouseUp(const MouseEvent& e) override { panel_->dragFile(e, true); }

  Cursor cursor() const override { return Cursor::Hand; }

 private:
  Model& model_;
  int index_;
  FilesPanel* panel_;
};

// The grid and list use the same file selection, progress and double-click handlers.
class PoolContents final : public Box {
 public:
  explicit PoolContents(FilesPanel& panel) : Box(Dir::Column, 1.f), panel_(panel) {}
  Size measure(float avail) override {
    if (!grid()) return Box::measure(avail);
    int cols = columns(avail);
    int rows = (static_cast<int>(children().size()) + cols - 1) / cols;
    return {avail, rows * (height(avail, cols) + tileGap)};
  }
  void layout() override {
    if (!grid()) return Box::layout();
    auto b = bounds();
    int cols = columns(b.w);
    float w = width(b.w, cols), h = height(b.w, cols);
    int i = 0;
    for (auto& child : children()) {
      child->setBounds({b.x + (i % cols) * (w + tileGap), b.y + (i / cols) * (h + tileGap), w, h});
      ++i;
    }
  }
 private:
  bool grid() const {
    return panel_.gridView() && !children().empty() && dynamic_cast<FileRow*>(children().front().get());
  }
  static int columns(float w) { return std::max(1, static_cast<int>((w + tileGap) / 112.f)); }
  static float width(float w, int cols) { return std::floor((w + tileGap) / cols - tileGap); }
  static float height(float w, int cols) { return std::round((width(w, cols) - 4) * 9 / 16) + 26; }
  static constexpr float tileGap = 6.f;
  FilesPanel& panel_;
};

}  // namespace

FilesPanel::FilesPanel(Model& model, media::Thumbnails& thumbs)
    : Panel(1, L"媒体池"), thumbnails(thumbs), model_(model), grid_(model.offline) {
  header()->add<Spacer>();
  auto* append = header()->add<Button>(L"加入时间线", [this] {
    if (onAddToTimeline) onAddToTimeline(model_.selectedFile);
  });
  append->tooltip = L"把选中的视频放到时间线的最后，用来剪辑和拼接";
  append->padX = 6;
  append->setIcon(Icon::Plus);
  append->iconSize = 11;
  remove_ = header()->add<Button>(Icon::Minus, [this] { if (onRemove) onRemove(); });
  remove_->flat = true;
  remove_->iconSize = 14;
  remove_->padX = 3;
  remove_->tooltip = L"移除导入的引用，保留原文件（Delete）";
  remove_->setVisible(false);
  viewMode_ = header()->add<Button>(grid_ ? Icon::List : Icon::Grid, [this] {
    grid_ = !grid_;
    viewMode_->setIcon(grid_ ? Icon::List : Icon::Grid);
    viewMode_->tooltip = grid_ ? L"切换为列表" : L"切换为缩略图";
    scroll_->scrollTo(0);
    requestLayout();
    invalidate();
  });
  viewMode_->tooltip = grid_ ? L"切换为列表" : L"切换为缩略图";
  viewMode_->flat = true;
  viewMode_->padX = 4;
  viewMode_->iconSize = 14;
  openFolder_ = header()->add<Button>(Icon::Folder, [this] {
    SHCreateDirectoryExW(nullptr, model_.saveFolder.c_str(), nullptr);
    ShellExecuteW(nullptr, L"open", model_.saveFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  });
  openFolder_->tooltip = L"在资源管理器中打开保存文件夹";
  openFolder_->flat = true;
  openFolder_->iconSize = 15;
  openFolder_->padX = 4;

  auto body = std::make_unique<Box>(Box::Dir::Column);
  auto tabsRow = std::make_unique<Box>(Box::Dir::Row, 0.f, Insets{8, 6, 8, 0});
  tabs_ = tabsRow->add<TabStrip>(std::vector<std::wstring>{L"全部", L"视频", L"照片"}, 0, [this](int) { scroll_->scrollTo(0); rebuild(); });
  tabs_->lp.cross = Align::End;
  tabsRow->add<Spacer>();
  open_ = tabsRow->add<Button>(L"打开视频", [this] { if (onImport) onImport(); });
  open_->padX = 5;
  open_->tooltip = L"从电脑选择视频加入时间线（Ctrl+O）";
  auto* refresh = tabsRow->add<Button>(Icon::Reset, [this] { if (onRefresh) onRefresh(); });
  refresh->tooltip = L"重新扫描录制文件夹（F5）";
  refresh->flat = true;
  tabsRow->lp.fixed = 28;
  body->addChild(std::move(tabsRow));

  auto list = std::make_unique<PoolContents>(*this);
  list_ = list.get();
  auto scroll = std::make_unique<ScrollView>(std::move(list));
  scroll->pad = Insets::all(6);
  scroll->lp.flex = 1;
  scroll_ = static_cast<ScrollView*>(body->addChild(std::move(scroll)));

  auto foot = std::make_unique<Bar>(Box::Dir::Row, 0.f, Insets{10, 0, 10, 0});
  foot->lp.fixed = 26;
  footer_ = foot->add<Label>(L"保存到：" + model_.saveFolder, theme::fontTiny, theme::dim);
  footer_->lp.flex = 1;
  footer_->tooltip = model_.saveFolder;
  body->addChild(std::move(foot));
  setBody(std::move(body));
  rebuild();
}

void FilesPanel::layout() {
  // Preserve a complete row of thumbnails in the stacked side panel.
  footer_->parent()->setVisible(bounds().h >= 206 || !window() || !window()->inPanel());
  Panel::layout();
}

void FilesPanel::pressFile(int index, Point p) {
  pressedFile_ = index;
  origin_ = p;
  dragging_ = false;
}

bool FilesPanel::cancelDrag() {
  bool was = pressedFile_ != -1;
  pressedFile_ = -1;
  if (dragging_ && onVideoDrag) onVideoDrag(-1, {}, true);
  dragging_ = false;
  return was;
}

void FilesPanel::dragFile(const MouseEvent& e, bool finish) {
  int index = pressedFile_;
  if (index < 0) return;
  if (e.cancelled || index >= static_cast<int>(model_.files.size()) || index != model_.selectedFile) {
    cancelDrag();
    return;
  }
  bool moved = dragging_ || std::abs(e.pos.x - origin_.x) > 6 || std::abs(e.pos.y - origin_.y) > 6;
  if (finish) pressedFile_ = -1;
  if (!moved) {
    if (finish && e.clicks == 2 && onOpenFile) onOpenFile(index);
    return;
  }
  const auto& f = model_.files[index];
  if (model_.demo || f.kind != FileKind::Video || f.path.empty() ||
      (f.state != FileState::Saved && f.state != FileState::Merged)) {
    cancelDrag();
    return;
  }
  dragging_ = !finish;
  if (onVideoDrag) onVideoDrag(index, e.pos, finish);
}

void FilesPanel::setMediaPage(bool value) {
  if (mediaPage_ == value) return;
  mediaPage_ = value;
  open_->setText(value ? L"导入素材" : L"打开视频");
  open_->tooltip = value ? L"将视频和照片导入媒体池（Ctrl+O）" : L"从电脑选择视频加入时间线（Ctrl+O）";
  remove_->setVisible(value && !model_.demo);
  requestLayout();
}

void FilesPanel::selectPath(const std::wstring& path) {
  for (size_t i = 0; i < model_.files.size(); ++i) {
    if (_wcsicmp(path.c_str(), model_.files[i].path.c_str())) continue;
    model_.selectedFile = static_cast<int>(i);
    tabs_->setSelected(0);
    scroll_->scrollTo(0);
    rebuild();
    break;
  }
}

void FilesPanel::rebuild() {
  cancelDrag();
  list_->clearChildren();
  int filter = tabs_->selected();
  int first = -1;
  bool selectedVisible = false;
  for (int i = 0; i < static_cast<int>(model_.files.size()); ++i) {
    const FileItem& f = model_.files[i];
    if (filter == 1 && f.kind != FileKind::Video) continue;
    if (filter == 2 && f.kind != FileKind::Photo) continue;
    if (first < 0) first = i;
    selectedVisible |= model_.selectedFile == i;
    list_->add<FileRow>(model_, i, this);
  }
  if (!selectedVisible) model_.selectedFile = first;
  if (onSelection) onSelection();
  if (first < 0) {
    auto* empty = list_->add<Label>(filter == 2 ? L"还没有照片" : L"录制或打开视频即可开始剪辑", theme::fontSmall, theme::dim);
    empty->align = Align::Center;
    empty->lp.fixed = 60;
  }
  footer_->setText(model_.demo ? L"演示素材  ·  仅供预览" : model_.saveFolder);
  footer_->tooltip = model_.saveFolder;
  requestLayout();
}

}  // namespace app
