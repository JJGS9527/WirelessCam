// Panel 5: the timeline. The takes lie one after another; this is where they are edited (step 5):
// click a take to select it and move the playhead, drag a take's edge to cut its start or end,
// drag a take to put it elsewhere, split at the playhead, delete, undo; then export.
#pragma once
#include "app/AppModel.h"
#include "app/Panel.h"
#include "media/Thumbnails.h"
namespace app {
class Editor;
class TimelineView;
class TimelinePanel : public Panel {
 public:
  TimelinePanel(Model& model, Editor& editor, media::Thumbnails& thumbs);
  void layout() override;
  void paint(ui::Canvas& c) override;
  std::function<void()> onPreview;
  std::function<void()> onRelink;
  void marker();
  void goTo();
  void fit();
  void toggleSnap();
  bool snapping() const { return snapping_; }
  bool cancelDrag();
  int mediaDrop(ui::Point p, bool finish);  // index before which the dragged video will be inserted
 private:
  Model& model_;
  Editor& editor_;
  TimelineView* view_;
  ui::Label* summary_;
  ui::Label* time_;
  ui::Button* undo_;
  ui::Button* redo_;
  ui::Button* split_;
  ui::Button* delete_;
  ui::Button* clear_;
  ui::Button* marker_;
  ui::Button* duplicate_;
  ui::Button* snap_;
  bool snapping_ = true;
  ui::Button* relink_;
  ui::Segmented* audio_;
  ui::Button* export_;
  ui::Button* cancel_;
  ui::Label* exportText_;
};
}  // namespace app
