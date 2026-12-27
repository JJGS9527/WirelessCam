#include "app/SourceMonitor.h"

#include "app/PreviewPanel.h"
#include "ui/Window.h"

#include <algorithm>

namespace app {
using namespace ui;

SourceMonitor::SourceMonitor(Model& project, Editor& timeline, HWND hwnd, UINT message)
    : project_(project), timeline_(timeline), source_(project.demo), transport_(source_, hwnd, message, L"", Editor::Role::Source) {
  source_.offline = true;
  source_.previewMode = 1;
  source_.takes.clear();
  source_.files.clear();
  source_.selectedFile = -1;
  source_.playhead = 0;
  viewer_ = add<PreviewPanel>(source_, nullptr, transport_);
  auto bar = std::make_unique<Bar>(Box::Dir::Row, 6.f, Insets{9, 0, 9, 0});
  markIn_ = bar->add<Button>(L"入点 I", [this] { mark(true); });
  markIn_->tooltip = L"以当前帧为选区的第一帧（I）";
  markOut_ = bar->add<Button>(L"出点 O", [this] { mark(false); });
  markOut_->tooltip = L"保留到当前帧为止（O）";
  reset_ = bar->add<Button>(Icon::Reset, [this] { resetRange(); });
  reset_->flat = true;
  reset_->tooltip = L"清除入点和出点（X）";
  range_ = bar->add<Label>(L"", theme::timeSmall, theme::dim);
  range_->lp.flex = 1;
  range_->align = Align::Center;
  append_ = bar->add<Button>(L"加入选区", [this] { append(); });
  append_->tooltip = L"将选区追加到时间线末尾（回车）";
  bar_ = static_cast<Box*>(addChild(std::move(bar)));
  transport_.onChanged = [this] { viewer_->invalidate(); };
  setVisible(false);
}

void SourceMonitor::layout() {
  auto b = bounds();
  float h = photo() ? 0.f : 34.f;
  const bool compact = b.w < 472;
  bar_->gap = compact ? 3.f : 6.f;
  markIn_->padX = markOut_->padX = append_->padX = compact ? 5.f : 9.f;
  reset_->padX = compact ? 4.f : 7.f;
  viewer_->setBounds({b.x, b.y, b.w, std::max(0.f, b.h - h)});
  bar_->setBounds({b.x, b.b() - h, b.w, h});
}

void SourceMonitor::activate(bool value) {
  if (active_ == value) return;
  active_ = value;
  setVisible(active_);
  if (active_) {
    refresh();
    timeline_.switchPlayerTo(transport_);
    viewer_->updateInfo();
    viewer_->invalidate();
  } else {
    transport_.switchPlayerTo(timeline_);
  }
}

double SourceMonitor::displayedTime() const { return viewer_->displayedTime(); }

bool SourceMonitor::ready() const {
  return !source_.takes.empty() && source_.timelineLength() > 0 &&
         (source_.demo || (source_.takes.front().info && source_.takes.front().info->ok));
}

bool SourceMonitor::photo() const {
  return !source_.files.empty() && source_.files.front().kind == FileKind::Photo;
}

void SourceMonitor::refresh(bool force) {
  if (!active_) return;
  int index = project_.selectedFile;
  const auto* item = index < 0 || index >= static_cast<int>(project_.files.size()) ? nullptr : &project_.files[index];
  const auto* old = source_.files.empty() ? nullptr : &source_.files.front();
  if (!force && ((!item && !old) || (item && old && item->path == old->path && item->name == old->name &&
                                     item->state == old->state && item->kind == old->kind))) return;
  source_.files.clear();
  source_.selectedFile = index;
  Take t;
  if (item) {
    source_.files.push_back(*item);
    t.file = narrow(item->name);
    if (source_.demo) {
      t.srcLength = t.length = item->kind == FileKind::Photo ? 1 : 6;
      for (const auto& take : project_.takes) {
        if (take.file != t.file) continue;
        t.srcLength = t.length = take.srcLength;
        t.pcWave = take.pcWave;
        t.phoneWave = take.phoneWave;
        break;
      }
    } else if (item->state == FileState::Failed) {
      t.error = item->projectSource ? L"素材不可用。将原文件放回后按 F5 可重试。" : item->note;
    } else if (item->path.empty() || item->state == FileState::Transferring || item->state == FileState::Aligning) {
      t.error = L"素材仍在录制或传输中，保存到电脑后即可监看。";
    } else {
      t.path = item->path;
    }
  }
  transport_.openSource(std::move(t));
  viewer_->setSourceKind(photo());
  bar_->setVisible(!photo());
  resetRange();
  requestLayout();
}

void SourceMonitor::tick() {
  if (!active_) return;
  refresh();
  transport_.tick();
  updateBar();
}

void SourceMonitor::frameReady() { viewer_->invalidate(); }

void SourceMonitor::onMessage() {
  transport_.onMessage();
  if (active_) {
    transport_.tick();
    viewer_->updateInfo();
    updateBar();
  }
}

void SourceMonitor::mark(bool left) {
  if (photo()) return window()->toast(L"照片仅供预览。");
  if (!ready()) return window()->toast(L"请先选择视频，等待读取完成后再设置入点和出点。");
  if (transport_.playing()) transport_.pause();
  const auto& take = source_.takes.front();
  double frame = source_.frameStart(take, std::min(source_.playhead, std::max(0., take.length - 1e-5)));
  if (left) {
    in_ = frame;
    if (in_ >= out() - 1e-6) out_ = -1;
  } else {
    // O includes the displayed frame. Internally every take uses an exclusive end.
    out_ = std::min(take.length, frame + source_.frameDuration(take, frame));
    if (in_ >= out_ - 1e-6) in_ = 0;
  }
  updateBar();
}

void SourceMonitor::resetRange() {
  in_ = 0;
  out_ = -1;
  updateBar();
}

void SourceMonitor::updateBar() {
  bool video = ready() && !photo();
  markIn_->setEnabled(video);
  markOut_->setEnabled(video);
  reset_->setEnabled(video && (in_ > 0 || out_ >= 0));
  append_->setEnabled(video && !project_.demo && !timeline_.exporting() && !timeline_.importing());
  std::wstring text;
  if (video) {
    text = clockText(in_, true) + (bar_->bounds().w < 472 ? L" – " : L"  -  ") + clockText(out(), true);
    if (bar_->bounds().w > 600) text += L"     /     " + clockText(out() - in_, true);
  }
  if (video && !source_.demo && bar_->bounds().w > 715) {
    const auto& frames = source_.takes.front().info->frames;
    auto first = std::lower_bound(frames.begin(), frames.end(), in_ - 1e-7);
    auto last = std::lower_bound(frames.begin(), frames.end(), out() - 1e-7);
    text += fmt(L"    %d 帧", static_cast<int>(last - first));
  }
  viewer_->setSourceRange(in_, out());
  range_->tooltip = text;
  range_->setText(text);
}

void SourceMonitor::append(int slot) {
  if (!active_) return;
  refresh();
  if (photo()) return window()->toast(L"照片仅供预览。");
  if (project_.demo) return window()->toast(L"演示模式下的示例文件不能加入时间线。");
  if (!ready()) return window()->toast(L"请先选择已保存到电脑的视频，等待读取完成。");
  if (timeline_.importing()) return window()->toast(L"请等待上一批素材加入时间线。");
  if (timeline_.insertRange(source_.takes.front(), in_, out(), slot) && onAppend) onAppend();
}

bool SourceMonitor::shortcut(const KeyEvent& e) {
  if (!active_ || e.ctrl || e.alt) return false;
  switch (e.vk) {
    case VK_SPACE: if (!e.repeat && !photo() && ready()) transport_.togglePlay(); return true;
    case VK_LEFT: case VK_RIGHT:
      if (!photo() && ready()) {
        int d = e.vk == VK_LEFT ? -1 : 1;
        if (e.shift) transport_.jumpSeconds(d);
        else transport_.stepFrames(d);
      }
      return true;
    case VK_HOME: case VK_UP: if (ready()) transport_.seek(0); return true;
    case VK_END: case VK_DOWN: if (ready()) transport_.seek(source_.timelineLength()); return true;
    case 'I': case 'O': if (!e.repeat) mark(e.vk == 'I'); return true;
    case 'X': resetRange(); return true;
    case VK_RETURN: if (!e.repeat) append(); return true;
    case VK_BACK: return true;
    default: return false;
  }
}

}  // namespace app
