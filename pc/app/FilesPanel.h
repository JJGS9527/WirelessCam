// Panel 1: recorded videos and photos with their transfer/merge state.
#pragma once

#include "app/AppModel.h"
#include "app/Panel.h"
#include "media/Thumbnails.h"

namespace app {

class FilesPanel : public Panel {
 public:
  FilesPanel(Model& model, media::Thumbnails& thumbnails);
  media::Thumbnails& thumbnails;
  std::function<void()> onImport;
  std::function<void()> onSelection;
  std::function<void()> onRemove;
  void setMediaPage(bool value);
  void layout() override;
  void selectPath(const std::wstring& path);
  std::function<void()> onRefresh;
  void rebuild();  // after files were added or removed
  bool gridView() const { return grid_; }
  std::function<void(int)> onOpenFile;       // double click on a video
  std::function<void(int)> onAddToTimeline;  // the header button, with the selected file
  std::function<void(int, ui::Point, bool)> onVideoDrag;  // -1 cancels, true ends the drag
  void pressFile(int index, ui::Point p);
  void dragFile(const ui::MouseEvent& e, bool finish);
  bool cancelDrag();
  bool dragging() const { return dragging_; }

 private:
  Model& model_;
  ui::TabStrip* tabs_;
  ui::Box* list_;
  ui::ScrollView* scroll_;
  ui::Label* footer_;
  ui::Button* openFolder_;
  ui::Button* viewMode_;
  ui::Button *open_, *remove_;
  bool mediaPage_ = false;
  bool grid_ = false;
  int pressedFile_ = -1;
  ui::Point origin_;
  bool dragging_ = false;
};

}  // namespace app
