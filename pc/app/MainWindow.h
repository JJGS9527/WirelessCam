// The main window: six workspaces sharing the same editor and phone,
// connected to the phone through the Rust core (or to a pretend phone with --demo).
#pragma once

#include "app/AppModel.h"
#include "app/CoreLink.h"
#include "ui/Window.h"

#include <atomic>
#include <memory>

namespace media {
class PreviewDecoder;
class Thumbnails;
}

namespace app {

class DemoPhone;
class Editor;
class Transfers;
class FilesPanel;
class PreviewPanel;
class SourceMonitor;
class PromptPanel;
class ControlPanel;
class ClipPanel;
class DeliveryPanel;
class Workspace;
class ScreenPanel;
class TimelinePanel;
class MeterPanel;

class MainWindow {
 public:
  // dataDir: where the core keeps state.json (paired phones, chosen microphone).
  MainWindow(bool demo, const std::wstring& dataDir, bool offline, const std::wstring& mediaDir);
  ~MainWindow();
  MainWindow(const MainWindow&) = delete;
  MainWindow& operator=(const MainWindow&) = delete;

  void show();
  void panelLayout(bool value);
  int currentPage() const;
  const ScreenPanel& screen() const { return *screen_; }
  void showScreen();
  double displayedTime() const;
  bool displayedProxy() const;
  bool allowPanelSwitch() const;
  bool flushProject();
  ui::Window& window() { return *window_; }
  ui::Window* promptWindow() { return promptWindow_.get(); }
  Model& model() { return model_; }
  const SourceMonitor& source() const { return *source_; }
  bool openScript(const std::wstring& path);
  bool openVideo(const std::wstring& path, bool relink = false);
  size_t readyThumbnails() const;
  bool exporting() const;
  bool importing() const;
  // Handles an event (JSON text) as if it came from the core; used by the demo phone and tests.
  bool injectEvent(const std::string& jsonText);

 private:
  static constexpr UINT kCoreMessage = WM_APP + 1;   // events are waiting in the core
  static constexpr UINT kFrameMessage = WM_APP + 2;  // the decoder has a new frame
  static constexpr UINT kMergeMessage = WM_APP + 3;  // a recording has been put together
  static constexpr UINT kEditorMessage = WM_APP + 4;     // the editor's background work is done
  static constexpr UINT kPlayFrameMessage = WM_APP + 5;  // the player has a new frame
  static constexpr UINT kThumbnailMessage = WM_APP + 6;
  static constexpr UINT kSourceMessage = WM_APP + 7;

  void onEvent(const json::Value& ev);
  void coreCommand(const std::string& json);
  void connectTo(const FoundPhone& phone);
  void askPin(const std::string& ip, const std::string& name, const std::wstring& error);
  void askAddress();
  void chooseVideo(bool relink);
  bool importMedia(const std::vector<std::wstring>& paths);
  void updateTitle();
  void saveNow();
  void updateSidePanel();
  void tick();
  void pollMic();
  bool shortcut(const ui::KeyEvent& e);
  void record();
  void photo();
  void popOutPrompt();
  void popInPrompt();
  void repaintAll();

  Model model_;
  std::wstring draftPath_;
  std::unique_ptr<ui::Window> window_;
  std::unique_ptr<ui::Window> promptWindow_;
  HWND hwnd_ = nullptr;
  std::unique_ptr<media::PreviewDecoder> decoder_;
  CoreLink core_;
  std::unique_ptr<DemoPhone> demoPhone_;
  std::unique_ptr<Transfers> transfers_;  // real mode: recordings from the phone to the PC
  std::unique_ptr<Editor> editor_;        // the timeline: playback, editing, export
  std::unique_ptr<media::Thumbnails> thumbs_;
  std::atomic<bool> playPosted_{false};
  std::atomic<bool> framePosted_{false};

  FilesPanel* files_ = nullptr;
  Workspace* workspace_ = nullptr;
  ScreenPanel* screen_ = nullptr;
  DeliveryPanel* delivery_ = nullptr;
  PreviewPanel* preview_ = nullptr;
  SourceMonitor* source_ = nullptr;
  PromptPanel* prompt_ = nullptr;
  ControlPanel* controls_ = nullptr;
  ClipPanel* clip_ = nullptr;
  TimelinePanel* timeline_ = nullptr;
  MeterPanel* meters_ = nullptr;

  int ticks_ = 0;
  float micPeak_ = -100;     // highest microphone peak since the last tick (for the waveform)
  double startAsked_ = -10;  // when recording was asked for and the phone has not started yet
  std::wstring micError_;
};

// Where recordings are saved by default: <project folder>\录制文件 when the app runs from the
// project's build folder, otherwise 录制文件 next to the program.
std::wstring defaultSaveFolder();

// %LOCALAPPDATA%\WirelessCam: the log, paired phones and the chosen microphone.
std::wstring appDataFolder();

}  // namespace app
