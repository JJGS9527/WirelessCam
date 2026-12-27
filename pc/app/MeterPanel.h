// Panel 6: level meters of the PC microphone, and the choice of microphone.
#pragma once

#include "app/AppModel.h"
#include "app/Panel.h"

#include <array>

namespace app {

class MeterView;

struct MicDevice {
  std::string id;
  std::wstring name;
  bool isDefault = false;
};

class MeterPanel : public Panel {
 public:
  explicit MeterPanel(Model& model);
  // Current levels in dBFS: peak L, peak R, RMS L, RMS R (about 30 times a second).
  void setLevels(const std::array<float, 4>& dbfs, bool playback = false, bool source = false);
  void setDevices(const json::Value& micDevicesEvent);
  void setError(const std::wstring& message);
  std::function<void(const std::string& id)> onPickDevice;  // "" = the Windows default

 private:
  void openDeviceList();

  Model& model_;
  MeterView* view_;
  ui::Button* gear_;
  std::vector<MicDevice> devices_;
  std::string selected_;
};

// Maps a level in dB to 0..1 of the meter height; matches the scale 0, -6, -12, -24, -36, -60.
float meterPosition(float db);

// "麦克风 (USB Audio Device)" -> "USB Audio Device".
std::wstring shortMicName(const std::wstring& name);

}  // namespace app
