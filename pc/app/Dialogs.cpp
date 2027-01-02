#include "app/Dialogs.h"

#include <algorithm>

namespace app {

using namespace ui;

namespace {

class InputDialogBox : public Box {
 public:
  InputDialogBox() : Box(Dir::Column, 12.f, Insets{22, 20, 22, 18}) {
    background = theme::popupBg;
    border = theme::line;
    radius = 8;
  }
  bool acceptsMouse() const override { return true; }
  std::function<void()> onEscape;
  bool onKeyDown(const KeyEvent& e) override {
    if (e.vk == VK_ESCAPE && onEscape) {
      auto cb = onEscape;
      cb();
      return true;
    }
    return false;
  }
  void paint(Canvas& c) override {
    Rect b = bounds();
    c.fillRound({b.x + 2, b.y + 6, b.w, b.h}, 8, Color::rgb(0x000000, 0.35f));
    Box::paint(c);
  }
};

}  // namespace

void showShortcuts(Window& window, bool screen) {
  const auto ws = window.clientSize();
  const bool compact = ws.w < 775;
  auto dlg = std::make_unique<InputDialogBox>();
  auto* title = dlg->add<Label>(screen ? L"屏幕录制与运镜快捷键" : L"剪辑与录制快捷键", Font{17, 600}, theme::text);
  title->lp.fixed = 26;
  auto* columns = dlg->add<Box>(Box::Dir::Row, compact ? 13.f : 32.f);
  auto column = [columns](const wchar_t* name) {
    auto* c = columns->add<Box>(Box::Dir::Column, 6.f);
    c->lp.flex = 1;
    c->add<Label>(name, Font{13, 600}, Color::rgb(0xff9678))->lp.fixed = 28;
    return c;
  };
  auto item = [compact](Box* c, const wchar_t* key, const wchar_t* action) {
    auto* row = c->add<Box>(Box::Dir::Row, compact ? 6.f : 10.f);
    row->lp.fixed = compact ? 36.f : 23.f;
    row->add<Label>(key, Font{12, 600}, theme::text)->lp.fixed = compact ? 103.f : 125.f;
    auto* text = row->add<Label>(action, compact ? theme::fontSmall : theme::fontBase, theme::dim);
    text->wrap = compact;
    text->lp.flex = 1;
  };
  if (screen) {
    auto* left = column(L"录屏与预览");
    auto* right = column(L"运镜曲线");
    item(left,L"Ctrl + F",L"按标题筛选录制窗口");
    item(left,L"Ctrl + O",L"打开录屏原片和曲线");
    item(left,L"F9",L"开始或停止录屏");
    item(left,L"Ctrl + Alt + F9",L"全局停止录制（可用时）");
    item(left,L"Esc",L"取消倒计时或停止录制");
    item(left,L"空格",L"播放或暂停");
    item(left,L"← / →",L"逐帧前进或后退");
    item(left,L"Home / End",L"跳到首帧或末帧");
    item(left,L"0",L"对比原片与运镜效果");
    item(left,L"预览区滚轮",L"调整缩放，Ctrl 微调");
    item(left,L"拖动预览",L"放大后平移镜头");
    item(left,L"Ctrl + S / E",L"保存曲线或导出成片");
    item(right,L"K / Delete",L"添加或删除关键帧");
    item(right,L"↑ / ↓",L"跳到相邻关键帧");
    item(right,L"L",L"锁定或解锁关键帧");
    item(right,L"N",L"切换关键帧吸附");
    item(right,L"I / O",L"标记重算起点和终点");
    item(right,L"Shift + 拖动",L"在曲线上选择时间范围");
    item(right,L"R",L"重算选区或前后各 2 秒");
    item(right,L"曲线区滚轮",L"以鼠标位置缩放时间标尺");
    item(right,L"Ctrl + 拖动",L"平移时间标尺");
    item(right,L"F",L"显示完整曲线");
    item(right,L"Ctrl + Z / Y",L"撤销或重做");
  } else {
    auto* left = column(L"时间线预览");
    item(left, L"空格", L"播放或暂停");
    item(left, L"←  /  →", L"上一帧或下一帧");
    item(left, L"Shift + ←  /  →", L"后退或前进一秒");
    item(left, L"↑  /  ↓", L"跳到片段开头");
    item(left, L"Home  /  End", L"跳到时间线首尾");
    item(left, L"Ctrl + G", L"输入时间定位播放头");
    item(left, L"M", L"添加或编辑标记");
    item(left, L"Ctrl + ←  /  →", L"跳到相邻标记");
    item(left, L"Ctrl + 滚轮", L"以鼠标位置为中心缩放");
    item(left, L"Ctrl + 0", L"显示整条时间线");
    auto* right = column(L"素材和剪辑");
    item(right, L"Ctrl + O  /  F5", L"打开视频或刷新素材");
    item(right, L"S", L"在播放头处分割");
    item(right, L"Q  /  W", L"剪掉播放头前或后的部分");
    item(right, L"Ctrl + D", L"复制所选片段");
    item(right, L"Delete", L"移除片段，保留源文件");
    item(right, L"Ctrl + Z  /  Y", L"撤销或重做");
    item(right, L"Esc", L"取消拖动或关闭弹窗");
    item(right, L"Ctrl + S", L"保存时间线和提词器");
    item(right, L"Ctrl + E", L"导出全部，按住 Shift 导出本段");
    item(right, L"F1", L"打开快捷键说明");
    item(left, L"N", L"开关播放头吸附，Shift 临时关闭");
    item(left, L"媒体页 I / O", L"以当前帧为选区首帧或尾帧");
    item(right, L"媒体页 X / 回车", L"清除范围或加入选区");
    item(right, L"Shift + 1 – 6", L"媒体、拍摄、剪辑、提词、交付、录屏");
  }
  auto* note = dlg->add<Label>(screen ?
      L"双击曲线可添加关键帧，拖动菱形改变时间和数值。选择贝塞尔后，拖动两侧的圆点调整速度。" :
      L"按住 Ctrl 拖播放头可逐帧预览。拖片段两端修剪，拖中间排序。双击标记改名，清空名称可移除。",
                               theme::fontBase, theme::dim);
  note->wrap = compact;
  note->lp.fixed = compact ? 40.f : 22.f;
  auto* bottom = dlg->add<Box>(Box::Dir::Row, 10.f);
  bottom->lp.fixed = 28;
  bottom->add<Label>(screen ? L"自动生成保留手调和锁定的帧，重置仅保留锁定帧。" : L"投屏时按空格开始或停止录像，回车拍照，M 打点，P 叠加提词。", theme::fontBase, theme::text);
  bottom->add<Spacer>();
  auto* close = bottom->add<Button>(L"关闭", [&window] { window.closePopup(); });
  close->padX = 18;
  close->setOn(true);
  float width = std::min(800.f, ws.w - 32);
  float height = dlg->measure(width).h;
  dlg->setBounds({std::round((ws.w - width) / 2), std::round((ws.h - height) / 2), width, height});
  window.openPopup(std::move(dlg), {}, true);
}

void showInputDialog(Window& window, InputDialogOptions o,
                     std::function<bool(const std::wstring& text, std::wstring& error)> onOk,
                     std::function<void()> onCancel) {
  auto dlg = std::make_unique<InputDialogBox>();
  auto* title = dlg->add<Label>(o.title, Font{15, 600}, theme::text);
  title->lp.fixed = 22;
  if (!o.message.empty()) {
    auto* msg = dlg->add<Label>(o.message, theme::fontBase, theme::dim);
    msg->wrap = true;
  }
  auto* field = dlg->add<TextEdit>();
  field->multiline = false;
  field->lp.fixed = 36;
  field->font = Font{o.digitsOnly ? 18.f : 15.f, 400};
  field->lineSpacing = 1.3f;
  field->placeholder = o.placeholder;
  field->maxLength = o.maxLength;
  if (o.allowChar) {
    field->allowChar = o.allowChar;
  } else if (o.digitsOnly) {
    field->allowChar = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
  }
  if (!o.initial.empty()) {
    field->setText(o.initial);
    field->selectAll();
  }
  // Always takes its line, so the dialog keeps its size when an error appears.
  auto* error = dlg->add<Label>(o.error, theme::fontSmall, Color::rgb(0xff8a8a));
  error->lp.fixed = 16;
  auto row = std::make_unique<Box>(Box::Dir::Row, 8.f);
  row->lp.fixed = 28;
  row->add<Spacer>();
  auto* cancel = row->add<Button>(L"取消");
  cancel->lp.crossSize = 28;
  cancel->padX = 16;
  auto* ok = row->add<Button>(o.okText);
  ok->setOn(true);
  ok->lp.crossSize = 28;
  ok->padX = 16;
  dlg->addChild(std::move(row));

  Window* w = &window;
  auto submit = [w, field, error, onOk] {
    std::wstring message = error->text();
    if (onOk(field->text(), message)) {
      w->closePopup();
      return;
    }
    error->setText(message);
    w->setFocus(field);
  };
  auto dismiss = [w, onCancel] {
    w->closePopup();
    if (onCancel) onCancel();
  };
  ok->onClick = submit;
  field->onSubmit = submit;
  cancel->onClick = dismiss;
  dlg->onEscape = dismiss;

  Size ws = window.clientSize();
  float width = 420;
  float height = dlg->measure(width).h;
  dlg->setBounds({std::round((ws.w - width) * 0.5f), std::round((ws.h - height) * 0.42f), width, height});
  window.openPopup(std::move(dlg), {}, true);
  window.setFocus(field);
}

}  // namespace app
