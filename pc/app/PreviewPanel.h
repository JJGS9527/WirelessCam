// Panel 2: live view from the phone or playback of the timeline, with the control bar below.
// While no phone is connected the picture area shows the phones that were found and how to
// connect.
#pragma once

#include "app/AppModel.h"
#include "app/Panel.h"

namespace media {
class PreviewDecoder;
}

namespace app {

class Editor;
class VideoView;
class ConnectOverlay;

class PreviewPanel : public Panel {
 public:
  // decoder may be null (demo mode): the picture is then a drawn stand-in.
  PreviewPanel(Model& model, media::PreviewDecoder* decoder, Editor& editor);
  void setMode(int mode);     // 0 live view, 1 timeline playback
  void syncFromModel();       // settings or capabilities changed
  void connectionChanged();   // connection state or the list of phones changed
  void statusChanged();       // a status event (focus state, lens, rotation, recording time)
  void frameReady();          // the decoder has a new frame
  double displayedTime() const;  // PTS of the picture that was actually drawn, -1 for no video
  std::pair<int, int> decodedSize() const;
  void setSourceKind(bool photo);
  void setSourceRange(double in, double out);
  void updateInfo();          // header text: picture size, frame rate, latency (twice a second)

  std::function<void()> onTogglePrompt;
  std::function<void(bool)> onPromptChange;
  std::function<void()> onRecord;
  std::function<void()> onModeChanged;
  std::function<void()> onPhoto;
  std::function<void()> onSettingsChanged;  // zoom or lens changed here
  std::function<void()> onPlayheadMoved;    // while playing back
  std::function<void(const FoundPhone&)> onConnectPhone;
  std::function<void()> onManualAddress;
  std::function<void()> onCancelConnect;
  std::function<void(const std::string& ip)> onForgetPhone;

  void layout() override;
  void paint(ui::Canvas& c) override;

 private:
  void setZoom(double zoom);
  void enterZoom();
  int lensIndex(double zoom) const;
  void updateEnabled();

  Model& model_;
  media::PreviewDecoder* decoder_;
  Editor& editor_;
  VideoView* video_;
  ConnectOverlay* overlay_;
  ui::Segmented* modeSwitch_;
  ui::Label* source_;
  int displayedTake_ = -1;
  double lastPlay_ = 0;
  bool photo_ = false;
  float markIn_ = 0, markOut_ = 1;
  ui::Label* info_;
  ui::Box* liveBar_;
  ui::Box* playBar_;
  ui::Segmented* lens_;
  ui::Segmented* speed_;
  ui::Label* zoomLabel_;
  ui::Label* hint_;
  ui::Slider* zoom_;
  ui::Button *zoomText_, *zoomDown_, *zoomUp_;
  ui::Widget* shutter_;
  ui::Widget* record_;
  ui::Button* grid_;
  ui::Button* promptButton_;
  ui::Button* play_;
  ui::Slider* position_;
  ui::Label* timeText_;
  std::vector<double> lensZooms_{1.0};
  double zoomMin_ = 1, zoomMax_ = 10;
};

}  // namespace app
