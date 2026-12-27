// Panel 4: phone status and camera settings (format, focus, exposure, white balance, other).
// The choices come from the phone's capabilities; every change goes to the phone at once.
#pragma once

#include "app/AppModel.h"
#include "app/Panel.h"

namespace app {

class StatusCard;

class ControlPanel : public Panel {
 public:
  explicit ControlPanel(Model& model);
  void layout() override;
  void syncFromModel();  // settings or capabilities changed
  void statusChanged();  // connection, battery, temperature, free space or latency changed
  std::function<void()> onSettingsChanged;  // a setting was changed here
  std::function<void()> onDisconnect;

 private:
  void updateEnabled();
  void changed();
  void showBeauty(bool show);
  void updateBeauty();
  void chooseBeauty(int preset);
  void chooseFormat(int width, int height, const std::string& codec, int fps, int bitrateChoice);
  int bitrateChoice() const;  // 0 automatic, 1 higher, 2 lower

  Model& model_;
  StatusCard* card_;
  ui::Segmented* mode_;
  ui::Button* beautyButton_;
  ui::ScrollView* scroll_;
  ui::Box* beautyBox_;
  ui::Toggle* beautyEnabled_;
  ui::Label* beautyHint_;
  ui::Button* beautyPresets_[4]{};
  ui::Segmented* beautyTabs_;
  ui::Box* skinBox_;
  ui::Box* shapeBox_;
  ui::Label* shapeStatus_;
  ui::Button* resetShape_;
  ui::Slider* beautySliders_[7]{};
  ui::Button* beautyValues_[7]{};
  ui::Widget* settingsBox_;
  ui::Widget* videoRows_;
  ui::Widget* photoRows_;
  ui::ComboBox* resolution_;
  ui::ComboBox* fps_;
  ui::ComboBox* codec_;
  ui::ComboBox* bitrate_;
  ui::ComboBox* photoSize_;
  ui::Segmented* focusMode_;
  ui::Widget* distanceRow_;
  ui::Slider* distance_;
  ui::Label* focusLabel_;
  ui::Label* distanceText_;
  ui::Segmented* exposureMode_;
  ui::Toggle* aeLock_;
  ui::Widget* evRow_;
  ui::Slider* ev_;
  ui::Label* evText_;
  ui::Widget* isoRow_;
  ui::Slider* iso_;
  ui::Label* isoText_;
  ui::Widget* shutterRow_;
  ui::Slider* shutter_;
  ui::Label* shutterText_;
  ui::ComboBox* wbMode_;
  ui::Toggle* awbLock_;
  ui::Widget* kelvinRow_;
  ui::Slider* kelvin_;
  ui::Label* kelvinText_;
  ui::Segmented* demoPhone_ = nullptr;
  ui::Segmented* demoPose_ = nullptr;
  ui::Widget* cameraRow_;
  ui::Segmented* camera_;
  ui::Widget *frameRow_, *ratioRow_, *fitRow_;
  ui::Segmented *frameMode_, *ratios_, *frameFit_;
  void chooseFraming(int index);
  void syncFraming();
  bool compactFrame_ = false;
  ui::ComboBox* flash_;
  ui::Toggle* torch_;
  ui::Toggle* stabilization_;
  ui::ComboBox* flip_;
  ui::ComboBox* rotation_;

  // Values behind the items of the lists above.
  std::vector<std::pair<int, int>> sizes_;
  std::vector<int> fpsValues_;
  std::vector<std::string> codecValues_;
  std::vector<std::pair<int, int>> photoSizes_;
  std::vector<std::string> wbValues_;
};

}  // namespace app
