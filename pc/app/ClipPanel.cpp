#include "app/ClipPanel.h"
#include "ui/Window.h"

#include <algorithm>
#include <cmath>

namespace app {

using namespace ui;

ClipPanel::ClipPanel(Model& m, Editor& e) : Panel(4, L"片段"), model_(m), editor_(e) {
  header()->add<Spacer>();
  prev_ = header()->add<Button>(L"上一段", [this] { select(-1); });
  next_ = header()->add<Button>(L"下一段", [this] { select(1); });
  auto box = std::make_unique<Box>(Box::Dir::Column, 0.f);
  empty_ = box->add<Box>(Box::Dir::Column, 12.f, Insets{14, 32, 14, 12});
  empty_->add<Label>(L"选择要编辑的片段", Font{14, 600}, theme::text);
  auto* hint = empty_->add<Label>(L"从媒体池加入视频，然后点选时间线上的片段，在这里逐帧修剪和调整音量。",
                                   theme::fontBase, theme::dim);
  hint->wrap = true;
  empty_->add<Button>(L"打开视频", [this] { if (onImport) onImport(); })->lp.fixed = 28;

  content_ = box->add<Box>(Box::Dir::Column, 6.f, Insets::all(12));
  auto label = [this](Font font, Color color, float height) {
    auto* l = content_->add<Label>(L"", font, color);
    l->lp.fixed = height;
    return l;
  };
  auto row = [this](float height) {
    auto* r = content_->add<Box>(Box::Dir::Row, 6.f);
    r->lp.fixed = height;
    return r;
  };

  file_ = label(theme::fontBold, theme::text, 20);
  format_ = label(theme::fontSmall, theme::dim, 18);
  duration_ = label(theme::fontBase, Color::rgb(0x9bc6ff), 20);
  relink_ = content_->add<Button>(L"重新关联素材", [this] { if (onRelink) onRelink(); });
  relink_->lp.fixed = 26;

  auto* range = row(26);
  range->add<Label>(L"源视频范围", theme::fontBold, theme::text);
  range->add<Spacer>();
  reset_ = range->add<Button>(L"还原范围", [this] { editor_.adjustRange(true, 0); });
  reset_->tooltip = L"从源文件的第一帧到最后一帧，可撤销";
  auto edge = [&](bool left) {
    auto* r = row(26);
    r->add<Label>(left ? L"入点" : L"出点", theme::fontSmall, theme::dim);
    auto* value = r->add<Label>(L"", theme::fontBase, theme::text);
    value->lp.flex = 1;
    for (int d : {-1, 1}) {
      int index = (left ? 0 : 2) + (d > 0 ? 1 : 0);
      auto* button = r->add<Button>(d < 0 ? L"−1 帧" : L"+1 帧", [this, left, d] { editor_.adjustRange(left, d); });
      button->padX = 5;
      button->tooltip = std::wstring(left ? L"入点" : L"出点") + (d < 0 ? L"提前一帧" : L"推迟一帧");
      step_[index] = button;
    }
    return value;
  };
  in_ = edge(true);
  out_ = edge(false);
  auto* locateRow = row(26);
  start_ = locateRow->add<Button>(L"定位首帧", [this] { locate(true); });
  end_ = locateRow->add<Button>(L"定位尾帧", [this] { locate(false); });
  start_->lp.flex = end_->lp.flex = 1;

  auto* volume = row(24);
  sound_ = volume->add<Label>(L"", theme::fontBold, theme::text);
  volume->add<Spacer>();
  level_ = volume->add<Label>(L"", theme::fontBase, Color::rgb(0x84dcb4));
  auto* volumeRow = row(24);
  gain_ = volumeRow->add<Slider>(0.f, 200.f, 100.f, [this](float v) {
    volumeTake_ = model_.selectedTake;
    level_->setText(fmt(L"%d%%", static_cast<int>(std::lround(v))));
  });
  gain_->lp.flex = 1;
  gain_->tooltip = L"调整该片段回放和导出的音量，超过 100% 时请留意电平过载";
  gain_->onRelease = [this](float v) {
    if (volumeTake_ == model_.selectedTake) editor_.setVolume(static_cast<int>(std::lround(v)));
    volumeTake_ = -1;
    refresh();
  };
  resetGain_ = volumeRow->add<Button>(Icon::Reset, [this] { editor_.setVolume(100); });
  resetGain_->tooltip = L"恢复原始音量";
  resetGain_->flat = true;
  markers_ = label(theme::fontSmall, theme::dim, 20);
  export_ = content_->add<Button>(L"仅导出此段", [this] { editor_.exportVideo(true); });
  export_->lp.fixed = 28;
  export_->setIcon(Icon::Export);
  export_->tooltip = L"按本段的入点、出点和音量导出 MP4（Ctrl+Shift+E）";
  setBody(std::make_unique<ScrollView>(std::move(box)));
  refresh();
}

void ClipPanel::select(int delta) {
  int i = model_.selectedTake + delta;
  if (i < 0 || i >= static_cast<int>(model_.takes.size()) || editor_.dragging()) return;
  model_.selectedTake = i;
  locate(true);
}

void ClipPanel::locate(bool first) {
  int i = model_.selectedTake;
  if (i < 0 || i >= static_cast<int>(model_.takes.size())) return;
  if (editor_.playing()) editor_.pause();
  const auto& t = model_.takes[i];
  double last = std::max(0., model_.frameStart(t, t.out() - 1e-4) - t.in);
  editor_.seek(t.start + (first ? 0. : last));
  refresh();
}

void ClipPanel::refresh() {
  int i = model_.selectedTake;
  int count = static_cast<int>(model_.takes.size());
  bool any = i >= 0 && i < count;
  if (window() && window()->inPanel())
    title()->setText(any ? fmt(L"控制面板  %02d", i + 1) : L"控制面板");
  else
    title()->setText(any ? fmt(L"片段 %02d", i + 1) : L"片段检查器");
  prev_->setEnabled(i > 0);
  next_->setEnabled(i + 1 < count);
  empty_->setVisible(!any);
  content_->setVisible(any);
  if (!any) return;
  const Take& t = model_.takes[i];
  auto name = t.path.empty() ? widen(t.file) : t.path.substr(t.path.find_last_of(L"\\/") + 1);
  file_->setText(name);
  file_->tooltip = t.path.empty() ? name : t.path;
  format_->color = t.error.empty() ? theme::dim : theme::warn;
  if (!t.error.empty()) format_->setText(t.error);
  else if (t.info) {
    auto& info = *t.info;
    bool rotated = info.rotation % 180 != 0;
    format_->setText(fmt(L"%d×%d · %.2f 帧/秒 · %s", rotated ? info.height : info.width,
                         rotated ? info.width : info.height, info.fps, widen(info.codec).c_str()));
  } else format_->setText(model_.demo ? L"演示片段 · 30 帧/秒" : t.path.empty() ? L"等待传输和合成" : L"正在读取视频");
  duration_->setText(L"时长 " + clockText(t.length, true) + L"   /   " + clockText(t.srcLength, true));
  bool can = editor_.canEdit(true) && (model_.demo || (t.info && t.error.empty()));
  relink_->setVisible(!t.error.empty());
  relink_->setEnabled(editor_.canEdit(true));
  in_->setText(clockText(t.in, true));
  out_->setText(clockText(t.out(), true));
  in_->tooltip = fmt(L"源文件 %.6f 秒", t.in);
  out_->tooltip = fmt(L"源文件 %.6f 秒，出点这一帧不计入片段", t.out());
  bool head = t.in > 1e-6, tail = t.out() < t.srcLength - 1e-6;
  bool more = t.length > model_.frameDuration(t, t.in) + 1e-6;
  reset_->setEnabled(can && (head || tail));
  step_[0]->setEnabled(can && head);
  step_[1]->setEnabled(can && more);
  step_[2]->setEnabled(can && more);
  step_[3]->setEnabled(can && tail);
  start_->setEnabled(can);
  end_->setEnabled(can);
  export_->setEnabled(can && !model_.demo);
  bool noSound = t.info && t.info->pcAudio < 0;
  sound_->setText(noSound ? L"无音频" : t.audio == AudioSource::Mute ? L"已静音" :
                  t.audio == AudioSource::Phone ? L"手机原声音量" : L"主音轨音量");
  gain_->setEnabled(can && !noSound && t.audio != AudioSource::Mute);
  resetGain_->setEnabled(can && !noSound && t.audio != AudioSource::Mute && t.volume != 100);
  if (!gain_->pressed()) {
    gain_->setValue(static_cast<float>(t.volume));
    level_->setText(fmt(L"%d%%", t.volume));
  }
  int n = 0;
  for (const auto& marker : t.markers) if (t.contains(marker)) ++n;
  markers_->setText(fmt(L"起始 %s   ·   %d 个标记", clockText(t.start, true).c_str(), n));
}

}  // namespace app
