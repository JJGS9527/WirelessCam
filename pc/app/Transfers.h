// What happens to a recording after the phone has it (step 4):
//   recording  - the PC microphone records along (Rust core, WAV + timing), clock sync samples
//                are kept;
//   download   - the video comes over Wi-Fi into <save folder>\.work (resumes after breaks);
//   merge      - the phone's video plus the PC sound lined up to it make the final MP4
//                (media::merge, on a worker thread);
//   delete     - the original (and its sidecar) is deleted on the phone.
// Photos are downloaded and then deleted on the phone. Files found on the phone that the PC does
// not know (recorded while it was not connected) are copied as they are, with the phone's sound.
// The list of unfinished jobs is kept in <data dir>\jobs.json, so they continue after a restart.
// The file list (Model::files) shows the unfinished jobs and the files in the save folder.
#pragma once

#include "app/AppModel.h"
#include "app/Json.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace media {
struct MergeResult;
}

namespace app {

struct Job {
  enum class Kind { Video, Photo };
  enum class Stage { Recording, Download, Merge, Delete, Failed };

  std::string file;  // name on the phone, also the job's id
  std::string sourceId;
  int64_t outputBytes = 0;
  Kind kind = Kind::Video;
  Stage stage = Stage::Download;
  // PC microphone recording ("" = none: the phone's own sound is kept).
  std::wstring wav;
  std::string audioId;
  bool audioDone = true;
  // From recordFinished or the sidecar file on the phone.
  bool haveInfo = false;
  int64_t t0MonoNs = 0, durationUs = 0, bytes = 0;
  int width = 0, height = 0, fps = 0;
  std::string codec;
  int64_t fallbackT0PcNs = 0;
  std::vector<std::array<int64_t, 3>> clock;
  // Progress.
  std::wstring downloaded;  // the phone file on the PC
  std::wstring output;      // the final file
  bool sidecarDeleted = false, fileDeleted = false;
  bool running = false;     // a download or merge is going on now
  float progress = 0;
  int attempts = 0;
  double retryAt = 0;       // nowSeconds() of the next attempt
  std::wstring error;
  int64_t createdMs = 0;
};

class Transfers {
 public:
  // command: sends a core command (JSON). hwnd/doneMsg: where the merge thread posts when done.
  Transfers(Model& model, std::wstring saveFolder, std::wstring dataDir, std::function<void(const std::string&)> command,
            HWND hwnd, UINT doneMsg);
  ~Transfers();
  Transfers(const Transfers&) = delete;
  Transfers& operator=(const Transfers&) = delete;

  // Right before asking the phone to record: the PC microphone starts recording.
  void startAudio();
  // The phone did not start: the PC recording is dropped.
  void dropAudio();
  bool audioPending() const { return !pendingAudio_.empty(); }

  // Core and phone events (UI thread).
  void onEvent(const json::Value& ev);
  // The merge thread posted doneMsg.
  void mergeFinished();
  // About once a second: retries, next steps.
  void tick();
  // Double click on a failed entry.
  void retry(const std::string& file);
  // A video exported from the timeline (step 5): shown as such in the list if it is in the save folder.
  void noteExported(const std::wstring& path, double seconds);
  // Something is still being transferred or put together.
  bool busy() const;
  void resume();  // after the timeline and callbacks are ready, including offline merges
  void refresh() { rebuildFiles(); }
  void syncProjectFiles();  // also list sources imported from outside the recording folder

  std::function<void()> onFilesChanged;  // Model::files was rebuilt
  std::function<void()> onProgress;      // only progress numbers changed
  std::function<void(const std::wstring&)> onMessage;
  std::function<void(const std::string& file)> onTakeUpdated;  // waves of a take arrived
  std::function<bool()> onSaveTimeline;

 private:
  Job* find(const std::string& file);
  bool save();
  bool saveFailed_ = false, recovered_ = false;
  double retrySaveAt_ = 0;
  int64_t connectionId_ = 0;
  std::string sourceId_;
  bool fromConnectedPhone(const Job& job) const;
  void load();
  void rebuildFiles();
  void setFileList(std::vector<FileItem> items, bool sourcesOnly = false);
  int projectVersion_ = -1;
  void updateProgress(const Job& j);
  void next();
  void startDownload(Job& j);
  void startMerge(Job& j);
  void finishWithoutMerge(Job& j);
  void startDelete(Job& j);
  void fail(Job& j, std::wstring message, bool retry);
  void done(Job& j);
  void readSidecar(Job& j, const std::wstring& path);
  std::wstring finalPath(const std::wstring& name) const;
  std::wstring workDir() const;
  void rememberFile(const std::wstring& name, const json::Object& meta);

  Model& model_;
  std::wstring saveFolder_;
  std::wstring dataDir_;
  std::function<void(const std::string&)> command_;
  HWND hwnd_;
  UINT doneMsg_;

  std::vector<std::unique_ptr<Job>> jobs_;
  bool connected_ = false;
  bool phoneRecording_ = false;
  std::string pendingAudio_;   // audio id waiting for recordStarted
  std::wstring pendingWav_;
  bool pendingDone_ = false;  // the microphone may fail before the phone confirms recordStarted
  double pendingAt_ = 0;
  std::vector<std::array<int64_t, 3>> recentClock_;  // last minute of clock samples
  std::string downloading_;    // file being downloaded
  std::map<std::string, std::wstring> droppedWavs_;  // PC recordings to remove once closed
  std::map<std::string, json::Value> library_;  // what we know about files in the save folder
  // What the sound said about the clock model in the last takes (ms; microphone delays no clock
  // sees). Their median is applied to takes too quiet to line up by sound.
  std::vector<double> lagHistory_;
  double learnedLag() const;

  // Merge thread.
  std::thread mergeThread_;
  std::atomic<bool> cancel_{false};
  std::atomic<float> mergeProgress_{0};
  std::mutex mergeMutex_;
  std::string merging_;
  std::unique_ptr<media::MergeResult> mergeResult_;
  bool mergeDone_ = false;
};

}  // namespace app
