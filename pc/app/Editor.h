// Step 5: the timeline as an editor. Keeps the player in step with the takes and the playhead,
// reads the files' frames and waves in the background, saves the timeline (so it is there again
// after a restart) and exports it. Without a player (demo) the edits work, playback is pretend.
#pragma once

#include "app/AppModel.h"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct ID3D11Device;
struct ID2D1Multithread;

namespace media {
class Player;
struct ExportResult;
}  // namespace media

namespace app {

class Editor {
 public:
  // message: posted to hwnd when background work is done; then call onMessage().
  enum class Role { Timeline, Source };
  Editor(Model& model, HWND hwnd, UINT message, std::wstring dataDir, Role role = Role::Timeline);
  ~Editor();
  Editor(const Editor&) = delete;
  Editor& operator=(const Editor&) = delete;

  // The source monitor borrows the playback device and never writes a project.
  bool sourceOnly() const { return role_ == Role::Source; }
  void switchPlayerTo(Editor& target);
  void openSource(Take take);
  bool insertRange(const Take& source, double in, double out, int slot = -1);
  void createPlayer(ID3D11Device* device, ID2D1Multithread* lock, std::function<void()> onFrame);
  media::Player* player() const { return player_.get(); }
  void load();       // the timeline saved last time (real mode)
  bool saveNow();
  void retryMissing();
  void onMessage();
  void tick();       // often (timer, painting while playing): follows edits and playback

  // ---- playback
  bool playing();
  void togglePlay();
  void pause();
  void seek(double t, bool scrub = false);
  void finishScrub();
  bool scrubbing() const { return scrubbing_; }
  void stepFrames(int n, bool scrub = false);  // to the next / previous frame (paused)
  void jumpSeconds(int seconds);
  void jumpMarker(int direction);
  void jumpClip(int dir);  // to the start of this / the next clip
  void setSpeed(float s);

  // ---- editing; false (and a toast) when it cannot be done now
  bool split();
  bool removeSelected();
  void beginDrag();  // before trimming or moving with the mouse: one undo step for the drag
  void endDrag(bool cancel = false);
  bool dragging() const { return dragging_; }
  bool duplicate();
  bool trimToHead(bool left);
  bool adjustRange(bool left, int direction);  // -1/+1 source frame, 0 restores the full clip
  bool setAudio(AudioSource source);
  bool setVolume(int percent);
  bool setMarker(int take, double srcTime, const std::wstring& text);
  bool relink(const std::wstring& path);
  bool dragTrim(int take, double in, double out);
  bool dragMove(int from, int to);
  bool undo();
  bool redo();
  std::wstring importMedia(const std::vector<std::wstring>& paths);
  bool removeMedia(const std::wstring& path);
  bool addFile(const std::wstring& path);
  bool addFiles(const std::vector<std::wstring>& paths, int slot = -1);
  bool importing() const { return !batch_.empty(); }
  std::function<void()> onImported;
  void clear();
  bool canEdit(bool quiet = false);

  // ---- export
  bool exporting() const { return exporting_; }
  float exportProgress() const { return exportProgress_; }
  void exportVideo(bool selectedOnly = false);
  void cancelExport();

  std::function<void(const std::wstring&)> onToast;
  std::function<void()> onChanged;  // takes or position changed: repaint
  std::function<void(const std::wstring& path, double seconds)> onExported;

 private:
  void request(const std::wstring& path, bool waves);
  void workLoop();
  void apply(const std::wstring& path, const std::shared_ptr<const media::MediaInfo>& info);
  void syncPlayer();
  void finishImport();
  std::vector<std::wstring> batch_;
  int batchSlot_ = -1;
  void save();
  void startExport(const std::wstring& out, int only);
  void toast(const std::wstring& s) {
    if (onToast) onToast(s);
  }

  Model& model_;
  HWND hwnd_;
  UINT message_;
  std::wstring dataDir_;
  const Role role_;
  std::unique_ptr<media::Player> player_;
  int syncedVersion_ = -1, savedVersion_ = -1;
  bool dragging_ = false, dragChanged_ = false, scrubbing_ = false;
  float speed_ = 1;
  int savedSelection_ = -1;
  double savedPosition_ = 0, lastSave_ = -10;
  bool saveFailed_ = false;

  // Background reading of the files.
  std::thread worker_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::atomic<bool> quit_{false};
  std::deque<std::pair<std::wstring, bool>> queue_;
  std::set<std::wstring> asked_;
  std::vector<std::pair<std::wstring, std::shared_ptr<const media::MediaInfo>>> done_;
  std::map<std::wstring, std::shared_ptr<const media::MediaInfo>> infos_;

  // Export.
  std::thread exportThread_;
  std::atomic<bool> exportCancel_{false};
  std::atomic<float> exportProgress_{0};
  std::atomic<bool> exporting_{false};
  std::unique_ptr<media::ExportResult> exportResult_;  // under mutex_
  std::wstring exportPath_;
};

}  // namespace app
